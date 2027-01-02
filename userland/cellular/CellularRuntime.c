/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularRuntime.h"

static int active(void *owner, uint64_t generation)
{
	const struct cell_runtime *r = owner;
	return r->platform.generation == generation && r->platform.active(r->platform.owner, generation) == 1;
}

static int ring(void *owner, uint32_t client, uint32_t signal)
{
	const struct cell_runtime *r = owner;
	return r->platform.ring(r->platform.owner, client, signal);
}

static int expired(struct cell_runtime_watch *w, uint16_t tid, uint64_t now, uint64_t timeout)
{
	if (w->transaction != tid)
		*w = (struct cell_runtime_watch){ now, tid };
	if (!tid || now - w->since < timeout)
		return 0;
	w->transaction = 0;
	return 1;
}

static void timers(struct cell_runtime *r)
{
	struct cell_link *l = &r->edge.client.link;
	for (unsigned i = 0; i < CELL_STATUS_COUNT; i++)
		if (expired(&r->status[i], l->waiting[i], r->now, r->timeout))
			cell_expire(l, i, l->waiting[i]);
	for (unsigned i = 0; i < CELL_STATUS_COUNT; i++) {
		struct cell_action *a = cell_action_for(l->control, i);
		if (a && expired(&r->request[a - l->control->active], a->tid, r->now, r->timeout))
			cell_control_expire(l, i, a->tid);
	}
}

/* Called after GLINK has released inbound intents and before any new TX.
 * Do not recurse through the QRTR receive path to submit a second segment. */
static void pump(void *owner)
{
	struct cell_runtime *r = owner;
	struct cell_link *l = &r->edge.client.link;
	r->pumped = 1;
	timers(r);
	if (r->platform.pump)
		r->platform.pump(r->platform.owner);
	/* Register at most once per live service. Do not retry denials or
	 * timeouts until the service changes or the owner explicitly asks. */
	for (unsigned i = 0; i < CELL_SOURCES; i++)
		if ((r->events & (1u << i)) && l->control && l->remote[i] &&
		    l->control->events[i] == CELL_OFFLINE)
			(void)cell_events_request(l, i, 1);
	if (l->status.source[CELL_UIM] == CELL_VALID && l->status.sim == SIM_READY) {
		for (unsigned i = CELL_NAS; i <= CELL_IMS_REG; i++) {
			if (i == CELL_VOICE || !l->remote[i] || l->waiting[i] || l->status.source[i] != CELL_STALE ||
			    (i == CELL_WDS && (l->session.provider || l->mux.provider || l->map.exclusive)))
				continue;
			(void)cell_refresh(l, i);
		}
	}
	(void)cell_uplink_step(&r->data, r->now);
	if (r->service.link && cell_service_pump(&r->service) < 0)
		r->service_error = 1;
	if (l->status.source[CELL_NAS] != CELL_VALID || l->status.serving.registration != REG_REGISTERED)
		r->radios = 0;
	else if (l->status.serving.radios != r->radios &&
		 (l->status.serving.radios & (RAT_LTE | RAT_NR)) && cell_signal_request(l))
		r->radios = l->status.serving.radios;
	timers(r);
}

int cell_runtime_open(struct cell_runtime *r, const struct cell_runtime_config *c,
		      uint8_t *storage, size_t bytes)
{
	if (!r || !c || r->platform.owner || !c->platform.owner || !c->platform.active ||
	    !c->platform.ring || !c->request_timeout || (c->events & ~CELL_EVENTS_ALL) || c->platform.generation <= r->edge.generation)
		return -1;
	struct cell_mpss_provider p = c->platform;
	p.owner = r;
	p.active = active;
	p.ring = ring;
	p.pump = pump;
	r->platform = c->platform;
	r->timeout = c->request_timeout;
	r->events = c->events;
	if (cell_mpss_edge_open(&r->edge, &p, &c->route, storage, bytes)) {
		r->platform = (struct cell_mpss_provider){ 0 };
		return -1;
	}
	struct cell_mpss *m = &r->edge.client;
	if (cell_mpss_wda(m, &r->wda, c->wda_port, c->wda_instance) ||
	    cell_mpss_watch_voice(m, c->voice_instance) ||
	    cell_uplink_open(&r->data, &m->link, &c->data) ||
	    (c->consumer.owner ? cell_service_open(&r->service, &m->link, m, &c->consumer) :
				 cell_mpss_control(m, &r->service.control))) {
		cell_runtime_close(r, p.generation);
		return -1;
	}
	return 0;
}

static int current(const struct cell_runtime *r, uint64_t generation)
{
	return r && r->platform.owner && r->edge.generation == generation;
}

enum cell_mpss_state cell_runtime_poll(struct cell_runtime *r, uint64_t generation, uint64_t now)
{
	if (!current(r, generation) || now < r->now)
		return CELL_MPSS_ERROR;
	if (r->paused)
		return CELL_MPSS_DOWN;
	r->now = now;
	r->pumped = 0;
	enum cell_mpss_state rc = cell_mpss_edge_poll(&r->edge, generation);
	if (rc == CELL_MPSS_ERROR) {
		cell_runtime_close(r, generation);
		return rc;
	}
	if (!r->pumped) {
		__builtin_memset(r->status, 0, sizeof r->status);
		__builtin_memset(r->request, 0, sizeof r->request);
		r->radios = 0;
		(void)cell_uplink_step(&r->data, now);
	}
	return rc;
}

static uint64_t delay(uint64_t now, uint64_t since, uint64_t limit)
{
	return now < since || now - since >= limit ? 0 : limit - (now - since);
}

uint64_t cell_runtime_delay(const struct cell_runtime *r, uint64_t now)
{
	if (!r || !r->platform.owner || r->paused)
		return UINT64_MAX;
	const struct cell_uplink *u = &r->data;
	uint64_t next = UINT64_MAX;
	if (u->phase != CELL_LINK_IDLE && u->phase != CELL_LINK_FAILED &&
	    u->phase != CELL_LINK_CONFIGURED && u->phase != CELL_LINK_PAUSED)
		next = delay(now, u->since, u->phase == CELL_LINK_RETRY ? u->config.reconnect : u->config.timeout);
	for (unsigned i = 0; i < CELL_STATUS_COUNT + CELL_ACTION_CHANNELS; i++) {
		const struct cell_runtime_watch *w = i < CELL_STATUS_COUNT ? r->status + i :
			r->request + (i - CELL_STATUS_COUNT);
		if (w->transaction) {
			uint64_t t = delay(now, w->since, r->timeout);
			if (t < next)
				next = t;
		}
	}
	return next;
}

void cell_runtime_sleep(struct cell_runtime *r, uint64_t generation)
{
	if (!current(r, generation) || r->paused)
		return;
	r->paused = 1;
	cell_service_pause(&r->service);
	cell_uplink_suspend(&r->data);
	struct cell_link *l = &r->edge.client.link;
	if (!r->service.link && l->control) {
		cell_control_lost(l, CELL_NAS);
		cell_control_lost(l, CELL_UIM);
		cell_control_lost(l, CELL_IMSA);
	}
	for (unsigned i = CELL_WMS; i < CELL_STATUS_COUNT; i++) {
		cell_expire(l, i, l->waiting[i]);
		if (l->status.source[i] != CELL_OFFLINE)
			l->status.source[i] = CELL_STALE;
	}
	l->status.sms_transport = SMS_UNKNOWN;
	l->status.calls = (struct cell_calls){ 0 };
	l->status.ims = (struct cell_ims){ 0 };
	l->status.ims_registration = (struct cell_ims_registration){ 0 };
	__builtin_memset(r->request, 0, sizeof r->request);
	__builtin_memset(r->status, 0, sizeof r->status);
	r->radios = 0;
}

int cell_runtime_wake(struct cell_runtime *r, uint64_t generation, uint64_t now)
{
	if (!current(r, generation) || !r->paused || now < r->now || !active(r, generation) ||
	    cell_uplink_wake(&r->data, now))
		return -1;
	r->now = now;
	r->paused = 0;
	cell_service_resume(&r->service);
	struct cell_link *l = &r->edge.client.link;
	for (unsigned i = 0; i <= CELL_IMS_REG; i++)
		if (i != CELL_VOICE && l->remote[i] && !l->waiting[i])
			(void)cell_refresh(l, i);
	return 0;
}

void cell_runtime_close(struct cell_runtime *r, uint64_t generation)
{
	if (!current(r, generation))
		return;
	uint64_t last = r->data.generation;
	if (last < r->edge.client.link.map.generation)
		last = r->edge.client.link.map.generation;
	if (last < r->edge.client.map_generation)
		last = r->edge.client.map_generation;
	uint64_t sequence = r->service.notice_sequence;
	cell_service_close(&r->service);
	cell_uplink_close(&r->data);
	cell_mpss_edge_close(&r->edge, generation);
	__builtin_memset(r, 0, sizeof *r);
	r->edge.generation = generation;
	r->edge.client.map_generation = last;
	r->service.notice_sequence = sequence;
}
