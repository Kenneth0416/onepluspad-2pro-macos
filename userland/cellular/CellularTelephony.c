/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularController.h"
#include "CellularTelephony.h"
#include <sys/errno.h>
#include <sys/kern_control.h>

/* One subscription, one granted socket, one workloop. The socket never
 * receives a modem handle and cannot select another SIM or endpoint. */
static struct {
	struct cell_controller *controller;
	struct cell_phone_policy policy;
	uint64_t generation, last, sms, voice, data;
	lck_grp_t *group;
	lck_mtx_t *lock;
	kern_ctl_ref ref;
	uint32_t unit;
	unsigned live, used, closing, pending, stopped, sleeping;
	struct cell_phone_request request;
	struct cell_phone_event event;
	struct cell_wms_receipt ack[16];
	struct cell_inbox_group groups[4];
	struct cell_sms_tpdu input[32], output[10];
	uint16_t text[CELL_PHONE_RECEIVE_UNITS];
	struct cell_delivery_entry entries[64];
	struct cell_delivery_tracker tracker;
	uint32_t phase;
	uint64_t lease;
	uint8_t reference, concat, watching, watch_requested, owns_data;
	uint8_t media_id, media_direction, media_invalid;
	enum cell_voice_path media;
} phone;

static void erase(void *data, size_t bytes)
{
	volatile uint8_t *p = data;
	while (bytes--)
		*p++ = 0;
}

static int live(void *context)
{
	return context == &phone && __atomic_load_n(&phone.live, __ATOMIC_ACQUIRE) &&
	       phone.policy.active(phone.policy.owner, phone.generation) == 1;
}

static void schedule(void)
{
	struct cell_controller *c = phone.controller;
	c->ops.schedule(c->ops.owner);
}

static errno_t connected(kern_ctl_ref ref, struct sockaddr_ctl *address, void **info)
{
	if (ref != phone.ref || !address->sc_unit || phone.policy.admit(phone.policy.owner) != 1)
		return EPERM;
	errno_t rc = EBUSY;
	lck_mtx_lock(phone.lock);
	if (!phone.used && !phone.closing) {
		*info = &phone;
		phone.used = 1;
		phone.unit = address->sc_unit;
		__atomic_store_n(&phone.live, 1, __ATOMIC_RELEASE);
		rc = 0;
	}
	lck_mtx_unlock(phone.lock);
	if (!rc)
		schedule();
	return rc;
}

static errno_t disconnected(kern_ctl_ref ref, uint32_t unit, void *info)
{
	int notify = 0;
	lck_mtx_lock(phone.lock);
	if (ref == phone.ref && info == &phone && phone.unit == unit) {
		/* Never reuse this socket unit for the next owner. */
		__atomic_store_n(&phone.live, 0, __ATOMIC_RELEASE);
		notify = 1;
	}
	lck_mtx_unlock(phone.lock);
	if (notify)
		schedule();
	return 0;
}

static errno_t submit(kern_ctl_ref ref, uint32_t unit, void *info, int opt, void *data, size_t bytes)
{
	if (opt != CELL_PHONE_ABI || !data || bytes != sizeof phone.request)
		return EINVAL;
	errno_t rc = ENOTCONN;
	lck_mtx_lock(phone.lock);
	if (ref == phone.ref && info == &phone && unit && unit == phone.unit && !phone.closing && !phone.sleeping &&
	    __atomic_load_n(&phone.live, __ATOMIC_ACQUIRE)) {
		rc = EBUSY;
		if (!phone.pending) {
			struct cell_phone_request *r = &phone.request;
			__builtin_memcpy(r, data, bytes);
			if (r->version != CELL_PHONE_ABI || r->id <= phone.last || r->confirmed != 1 ||
			    r->operation < CELL_PHONE_CONNECT || r->operation > CELL_PHONE_AUDIO_OFF ||
			    r->digits > sizeof r->number || r->units > CELL_PHONE_UNITS || r->delivery > 1) {
				erase(r, sizeof *r);
				rc = EINVAL;
			} else {
				phone.last = r->id;
				phone.pending = 1;
				rc = 0;
			}
		}
	}
	lck_mtx_unlock(phone.lock);
	if (!rc)
		schedule();
	return rc;
}

static int emit(unsigned kind)
{
	struct cell_phone_event *e = &phone.event;
	e->version = CELL_PHONE_ABI;
	e->kind = kind;
	int accepted = live(&phone) &&
		!ctl_enqueuedata(phone.ref, phone.unit, e, sizeof *e, CTL_DATA_EOR);
	erase(e, sizeof *e);
	return accepted;
}

static int incoming(void *context, const struct cell_wms_event *e)
{
	if (!live(context) || e->kind != CELL_WMS_STORED || !e->notice)
		return 0;
	phone.event.token = e->notice;
	return emit(CELL_PHONE_STORED);
}

static int message(void *context, const struct cell_wms_event *e, const uint16_t *text, size_t units)
{
	if (!live(context) || units > CELL_PHONE_RECEIVE_UNITS || e->count > 10)
		return 0;
	if (!text)
		return 1; /* accepted by this owner's bounded reassembly pool */
	size_t n = 2 + (e->part.data[1] + 1) / 2;
	if (n > sizeof phone.event.origin || e->part.length < 1 + n)
		return 0;
	__builtin_memcpy(phone.event.origin, e->part.data + 1, n);
	__builtin_memcpy(phone.event.text, text, units * sizeof *text);
	phone.event.units = (uint16_t)units;
	phone.event.count = e->count;
	phone.event.token = e->notice;
	return emit(CELL_PHONE_MESSAGE);
}

static int delivery(void *context, const struct cell_delivery_result *r)
{
	if (!live(context))
		return 0;
	phone.event.id = r->job;
	phone.event.state = r->part;
	phone.event.result = r->overall;
	phone.event.count = r->count;
	phone.event.sequence = r->sequence;
	return emit(CELL_PHONE_DELIVERY);
}

static void calls(const struct cell_service *s)
{
	struct cell_phone_event *e = &phone.event;
	const struct cell_voice *v = &s->voice;
	struct cell_voice_capability cap = cell_voice_service(&s->link->status);
	e->circuit = cap.circuit;
	e->ims = cap.ims;
	e->access = s->link->status.ims.voice_access;
	e->token = v->revision;
	if (!v->valid || v->blocked || v->count > CELL_PHONE_MAX_CALLS) {
		e->error = v->count > CELL_PHONE_MAX_CALLS ? EOVERFLOW : ESTALE;
	} else {
		e->count = v->count;
		for (unsigned i = 0; i < v->count; i++) {
			const struct cell_voice_call *a = &v->calls[i];
			e->calls[i] = (struct cell_phone_call){ a->id, a->state, a->type, a->direction, a->mode };
		}
	}
	(void)emit(CELL_PHONE_CALLS);
}

static int current_audio(const struct cell_service *s)
{
	return s->link && phone.watching && !phone.media_invalid &&
	       cell_voice_path_for_call(&s->voice, &s->link->status, s->voice.revision,
					phone.media_id) == phone.media &&
	       s->voice.calls[0].direction == phone.media_direction;
}

static void close_audio(void)
{
	if (!phone.media)
		return;
	phone.policy.close_audio(phone.policy.owner, phone.generation, phone.media_id);
	phone.media = CELL_MEDIA_NONE;
	phone.media_id = phone.media_direction = phone.media_invalid = 0;
	(void)emit(CELL_PHONE_AUDIO);
}

static errno_t open_audio(const struct cell_service *s, const struct cell_phone_request *r)
{
	if (!phone.policy.open_audio || !phone.policy.close_audio)
		return ENOTSUP;
	if (phone.media || !phone.watching || s->voice.waiting)
		return EBUSY;
	enum cell_voice_path path = cell_voice_path_for_call(&s->voice, &s->link->status,
							    r->token, r->call_id);
	if (!path)
		return ESTALE;
	int error = phone.policy.open_audio(phone.policy.owner, phone.generation, r->call_id, path);
	if (error)
		return error;
	phone.media = path;
	phone.media_id = r->call_id;
	phone.media_direction = s->voice.calls[0].direction;
	if (!live(&phone)) {
		close_audio();
		return ECANCELED;
	}
	phone.event.id = r->id;
	phone.event.token = r->token;
	phone.event.state = path;
	if (!emit(CELL_PHONE_AUDIO)) {
		close_audio();
		return ENOBUFS;
	}
	return 0;
}

static void changed(void *context, const struct cell_completion *r)
{
	if (!live(context) || (r->source != CELL_WMS && r->source != CELL_VOICE))
		return;
	int voice = r->source == CELL_VOICE;
	/* Latch even a transient end/hold before a later indication in this
	 * same GLINK poll can reuse the ID. Teardown runs off the RX path. */
	if (voice && phone.media && !current_audio(&phone.controller->runtime.service))
		phone.media_invalid = 1;
	if (r->event == CELL_NOTICE) {
		if (voice && phone.watching)
			calls(&phone.controller->runtime.service);
		return;
	}
	if (voice && r->event == CELL_LOST)
		phone.watching = 0;
	if (voice && r->message == CELL_VOICE_REGISTER && r->voice == CELL_VOICE_ACCEPTED)
		phone.watching = phone.watch_requested;
	if (!voice && r->message == CELL_WMS_ACK)
		return;
	struct cell_phone_event *e = &phone.event;
	e->id = voice ? phone.voice : phone.sms;
	e->source = r->source;
	e->message = r->message;
	e->transaction = r->transaction;
	e->state = r->event;
	e->result = voice ? (unsigned)r->voice : (unsigned)r->sms;
	(void)emit(CELL_PHONE_COMPLETION);
	if (voice) {
		phone.voice = 0;
		if (r->message == CELL_VOICE_REFRESH && r->voice == CELL_VOICE_ACCEPTED)
			calls(&phone.controller->runtime.service);
	} else if (r->sms != CELL_WMS_MORE) {
		phone.sms = 0;
	}
}

static uint64_t seconds(void *context)
{
	(void)context;
	return phone.policy.seconds(phone.policy.owner);
}

static uint16_t watch_sms(struct cell_service *s)
{
	if (s->listening)
		return 0;
	struct cell_inbox_config cfg = {
		.groups = phone.groups, .capacity = 4, .parts = phone.input, .slots = 32,
		.text = phone.text, .units = CELL_PHONE_RECEIVE_UNITS, .lifetime = 900,
		.now = seconds, .accept = message, .context = &phone
	};
	if ((!s->inbox.config.session && cell_service_inbox(s, &cfg)) || cell_service_storage(s, seconds, 60))
		return 0;
	return cell_service_watch(s, CELL_WMS, CELL_WMS_REPORT, 1);
}

static errno_t dispatch(struct cell_runtime *runtime, uint64_t now, uint16_t *tid)
{
	const struct cell_phone_request *r = &phone.request;
	struct cell_service *s = &runtime->service;
	if (runtime->paused || s->suspended || !s->link || s->consumer.owner != &phone)
		return ENETDOWN;
	if (phone.policy.allow(phone.policy.owner, r) != 1 || !live(&phone))
		return EPERM;
	int voice = r->operation >= CELL_PHONE_CALLS_ON;
	uint16_t tx = 0;
	switch (r->operation) {
	case CELL_PHONE_CONNECT:
		if (cell_uplink_connect(&runtime->data, now))
			return EBUSY;
		phone.owns_data = 1;
		phone.data = r->id;
		phone.phase = UINT32_MAX;
		return 0;
	case CELL_PHONE_DISCONNECT:
		if (!phone.owns_data)
			return EPERM;
		if (cell_uplink_disconnect(&runtime->data, now))
			return EBUSY;
		phone.owns_data = 2;
		phone.data = r->id;
		phone.phase = UINT32_MAX;
		return 0;
	case CELL_PHONE_SMS_ON:
		tx = watch_sms(s);
		break;
	case CELL_PHONE_SMS_OFF:
		tx = cell_service_watch(s, CELL_WMS, CELL_WMS_REPORT, 0);
		break;
	case CELL_PHONE_SEND: {
		if (!r->digits || !r->units || (r->delivery && !phone.policy.utc))
			return EINVAL;
		struct cell_sms_target to = { r->number, r->digits, phone.reference, phone.concat };
		tx = cell_service_send_tracked(s, &to, r->text, r->units, phone.output, 10, 1,
					       r->delivery ? &phone.tracker : NULL, r->delivery ? r->id : 0);
		if (tx) {
			phone.reference += s->sms.count;
			phone.concat++;
		}
		break;
	}
	case CELL_PHONE_READ:
		tx = cell_service_read_notice(s, r->token, 1);
		break;
	case CELL_PHONE_CALLS_ON:
	case CELL_PHONE_CALLS_OFF: {
		int on = r->operation == CELL_PHONE_CALLS_ON;
		tx = cell_service_watch(s, CELL_VOICE, CELL_VOICE_REGISTER, on);
		if (tx) {
			phone.watch_requested = (uint8_t)on;
			if (!on)
				phone.watching = 0;
		}
		break;
	}
	case CELL_PHONE_CALL_LIST:
		tx = cell_service_calls(s);
		break;
	case CELL_PHONE_AUDIO_ON:
		return open_audio(s, r);
	case CELL_PHONE_AUDIO_OFF:
		close_audio();
		return 0;
	case CELL_PHONE_DIAL:
		tx = cell_service_dial(s, r->number, r->digits, 1);
		break;
	case CELL_PHONE_ANSWER:
	case CELL_PHONE_END:
		tx = cell_service_action(s, r->token, r->call_id,
					 r->operation == CELL_PHONE_ANSWER ? CELL_VOICE_ANSWER : CELL_VOICE_END, 1);
		break;
	default:
		return EINVAL;
	}
	if (!tx)
		return EAGAIN;
	if (voice)
		phone.voice = r->id;
	else
		phone.sms = r->id;
	*tid = tx;
	return 0;
}

int cell_telephony_reconnect(const struct cell_controller *c)
{
	return c && phone.controller == c && phone.owns_data == 1 && !phone.stopped && live(&phone);
}

void cell_telephony_sleep(struct cell_controller *c, int sleeping)
{
	if (!c || phone.controller != c || phone.stopped)
		return;
	lck_mtx_lock(phone.lock);
	phone.sleeping = !!sleeping;
	unsigned canceled = phone.pending;
	if (canceled) {
		phone.event.id = phone.request.id;
		phone.event.message = phone.request.operation;
		phone.event.error = ECANCELED;
		erase(&phone.request, sizeof phone.request);
		phone.pending = 0;
	}
	lck_mtx_unlock(phone.lock);
	if (canceled)
		(void)emit(CELL_PHONE_DISPATCH);
	if (sleeping)
		close_audio();
}

void cell_telephony_check(struct cell_controller *c, uint64_t now)
{
	if (!c || phone.controller != c || phone.generation != c->runtime.edge.generation || phone.stopped)
		return;
	lck_mtx_lock(phone.lock);
	unsigned used = phone.used;
	lck_mtx_unlock(phone.lock);
	if (!used || live(&phone))
		return;
	cell_service_pause(&c->runtime.service);
	if (phone.owns_data) {
		struct cell_uplink *u = &c->runtime.data;
		u->wanted = 0;
		if (!c->runtime.paused && cell_uplink_disconnect(u, now))
			cell_map_unbind(u->link, u->generation);
	}
	cell_telephony_offline(c);
}

void cell_telephony_poll(struct cell_controller *c, uint64_t now)
{
	if (!c || phone.controller != c || phone.generation != c->runtime.edge.generation || phone.stopped)
		return;
	if (!live(&phone)) {
		cell_telephony_check(c, now);
		return;
	}
	lck_mtx_lock(phone.lock);
	unsigned pending = phone.pending;
	lck_mtx_unlock(phone.lock);
	if (pending) {
		uint16_t tx = 0;
		errno_t error = dispatch(&c->runtime, now, &tx);
		phone.event.id = phone.request.id;
		phone.event.message = phone.request.operation;
		phone.event.error = error;
		phone.event.transaction = tx;
		erase(&phone.request, sizeof phone.request);
		lck_mtx_lock(phone.lock);
		phone.pending = 0;
		lck_mtx_unlock(phone.lock);
		(void)emit(CELL_PHONE_DISPATCH);
		if (!error)
			schedule();
	}
	if (phone.media && !current_audio(&c->runtime.service))
		close_audio();
	const struct cell_uplink *u = &c->runtime.data;
	if (!phone.sleeping && phone.owns_data && (phone.phase != u->phase || phone.lease != u->generation)) {
		phone.event.id = phone.data;
		phone.event.state = u->phase;
		phone.event.token = u->generation;
		phone.event.family = u->config.target.family;
		if (emit(CELL_PHONE_LINK)) {
			phone.phase = u->phase;
			phone.lease = u->generation;
			if (u->phase == CELL_LINK_IDLE)
				phone.owns_data = 0;
		}
	}
}

void cell_telephony_offline(struct cell_controller *c)
{
	if (!c || phone.controller != c || phone.stopped)
		return;
	close_audio();
	lck_mtx_lock(phone.lock);
	phone.closing = phone.stopped = 1;
	unsigned notify = __atomic_exchange_n(&phone.live, 0, __ATOMIC_ACQ_REL);
	erase(&phone.request, sizeof phone.request);
	phone.pending = 0;
	lck_mtx_unlock(phone.lock);
	if (notify) {
		/* Wake a blocked reader even when the application grant expired.
		 * This last datagram contains no subscription or request data. */
		erase(&phone.event, sizeof phone.event);
		phone.event.version = CELL_PHONE_ABI;
		phone.event.kind = CELL_PHONE_OFFLINE;
		(void)ctl_enqueuedata(phone.ref, phone.unit, &phone.event, sizeof phone.event, CTL_DATA_EOR);
	}
}

static void dispose(void)
{
	if (phone.lock)
		lck_mtx_free(phone.lock, phone.group);
	if (phone.group)
		lck_grp_free(phone.group);
	erase(&phone, sizeof phone);
}

int cell_telephony_register(struct cell_controller *c, struct cell_runtime_config *config,
			    const struct cell_phone_policy *policy)
{
	if (!c || !c->lock || c->closing || c->runtime.platform.owner || phone.controller ||
	    !config || config->consumer.owner || !config->platform.generation ||
	    !policy || !policy->owner || !policy->admit || !policy->active || !policy->allow || !policy->seconds)
		return EINVAL;
	phone.controller = c;
	phone.policy = *policy;
	phone.generation = config->platform.generation;
	phone.tracker = (struct cell_delivery_tracker){
		.entries = phone.entries, .capacity = 64, .lifetime = 86400,
		.now = policy->utc, .context = policy->owner
	};
	phone.group = lck_grp_alloc_init(CELL_PHONE_NAME, NULL);
	if (phone.group)
		phone.lock = lck_mtx_alloc_init(phone.group, NULL);
	struct kern_ctl_reg reg = {
		.ctl_name = CELL_PHONE_NAME, .ctl_flags = CTL_FLAG_PRIVILEGED,
		.ctl_recvsize = 64 * 1024, .ctl_connect = connected, .ctl_disconnect = disconnected,
		.ctl_setopt = submit
	};
	errno_t error = phone.lock ? ctl_register(&reg, &phone.ref) : ENOMEM;
	if (error) {
		dispose();
		return error;
	}
	config->consumer = (struct cell_consumer){
		.owner = &phone, .receipts = phone.ack, .capacity = 16,
		.changed = changed, .incoming = incoming, .delivery = delivery, .active = live
	};
	return 0;
}

int cell_telephony_unregister(struct cell_controller *c)
{
	if (!c || phone.controller != c)
		return ENOENT;
	if (c->runtime.platform.owner)
		return EBUSY;
	cell_telephony_offline(c);
	int rc = ctl_deregister(phone.ref);
	if (!rc)
		dispose();
	return rc;
}
