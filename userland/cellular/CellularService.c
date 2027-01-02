/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularService.h"

static void wipe(void *buffer, size_t bytes)
{
	volatile uint8_t *p = buffer;
	while (bytes--)
		*p++ = 0;
}

static int ready(const struct cell_service *s)
{
	return s && !s->suspended && s->link && s->link->control == &s->control &&
	       (!s->consumer.active || s->consumer.active(s->consumer.owner) == 1) &&
	       s->link->status.source[CELL_UIM] == CELL_VALID && s->link->status.sim == SIM_READY;
}

static void clear_receipts(struct cell_service *s)
{
	wipe(s->consumer.receipts, s->consumer.capacity * sizeof s->single);
	s->head = s->count = 0;
}

static int fresh(const struct cell_wms_notice *n, uint64_t now, uint64_t lifetime)
{
	return n->token && now >= n->time && now - n->time < lifetime;
}

static void reap(struct cell_service *s)
{
	struct cell_stored_state *q = &s->stored;
	if (!q->now)
		return;
	uint64_t now = q->now(s->consumer.owner);
	if (now < q->last) {
		wipe(q, sizeof *q);
		return;
	}
	q->last = now;
	for (unsigned i = 0; i < CELL_STORED_SLOTS; i++)
		if (q->queue[i].token && !fresh(&q->queue[i], now, q->lifetime))
			wipe(q->queue + i, sizeof q->queue[i]);
	if (q->reading.token && !fresh(&q->reading, now, q->lifetime))
		wipe(&q->reading, sizeof q->reading);
}

static uint64_t remember(struct cell_service *s, const QcomQmiMessage *m)
{
	struct cell_stored_state *q = &s->stored;
	struct cell_wms_notice n;
	reap(s);
	if (!q->now || !wms_location(m->tlvs, m->length, &n))
		return 0;
	struct cell_wms_notice *slot = NULL;
	for (unsigned i = 0; i < CELL_STORED_SLOTS; i++) {
		struct cell_wms_notice *prev = q->queue + i;
		if (prev->token && prev->storage == n.storage && prev->index == n.index)
			wipe(prev, sizeof *prev);
		if (!slot && !prev->token)
			slot = prev;
	}
	if (q->reading.storage == n.storage && q->reading.index == n.index)
		wipe(&q->reading, sizeof q->reading);
	if (!slot || s->notice_sequence == UINT64_MAX)
		return 0;
	n.token = ++s->notice_sequence;
	n.time = q->last;
	*slot = n;
	return n.token;
}

static enum cell_wms_result sms_result(struct cell_service *s, const QcomQmiMessage *m)
{
	struct cell_wms_event e = { 0 };
	enum cell_wms_result result = wms_complete(&s->sms, m->transaction, m->message,
						 m->tlvs, m->length, &e);
	if (m->message == CELL_WMS_READ && result != CELL_WMS_IGNORED) {
		reap(s);
		struct cell_wms_notice *n = &s->stored.reading;
		if (result == CELL_WMS_ACCEPTED) {
			if (!n->token || !s->listening || !ready(s)) {
				result = CELL_WMS_EXPIRED;
			} else {
				e.notice = n->token;
				e.has_ims = n->has_ims;
				e.ims = n->ims;
				if (s->inbox.config.session)
					(void)cell_inbox_incoming(&s->inbox, &e);
				else if (s->consumer.incoming)
					(void)s->consumer.incoming(s->consumer.owner, &e);
			}
		}
		wipe(n, sizeof *n);
	}
	wipe(&e, sizeof e);
	return result;
}

static void receive_sms(struct cell_service *s, const QcomQmiMessage *m)
{
	struct cell_wms_event e;

	if (!ready(s) || !s->listening || m->message != CELL_WMS_REPORT)
		return;
	if (cell_wms_receive(&s->sms, m->message, m->tlvs, m->length, &e) != CELL_WMS_NONE) {
		if (e.kind == CELL_WMS_STORED && s->consumer.incoming)
			e.notice = remember(s, m);
		int room = s->count < s->consumer.capacity;
		int accepted = 0;
		if (!e.ack_required || room) {
			if (e.kind == CELL_WMS_RECEIPT) {
				struct cell_delivery_result result;
				if (s->consumer.delivery && cell_wms_match(&s->sms, &e, &result))
					accepted = s->consumer.delivery(s->consumer.owner, &result);
			} else if (s->inbox.config.session && e.kind == CELL_WMS_DELIVER)
				accepted = cell_inbox_incoming(&s->inbox, &e);
			else if (s->consumer.incoming)
				accepted = s->consumer.incoming(s->consumer.owner, &e);
		}
		if (accepted == 1 && e.ack_required) {
			size_t slot = (s->head + s->count) % s->consumer.capacity;
			if (wms_take(&s->sms, &e, s->consumer.receipts + slot))
				s->count++;
		} else if (e.ack_required) {
			(void)wms_take(&s->sms, &e, NULL);
		}
	}
	wipe(&e, sizeof e);
}

static void changed(void *context, enum cell_source source, enum cell_control_event event,
		    const QcomQmiMessage *m)
{
	struct cell_service *s = context;
	struct cell_completion r = { .source = source, .event = event, .message = m->message,
				      .transaction = m->transaction };

	if (source == CELL_WMS) {
		if (event == CELL_LOST) {
			cell_inbox_reset(&s->inbox);
			cell_wms_reset(&s->sms);
			wipe(&s->stored, sizeof s->stored);
			clear_receipts(s);
			s->listening = 0;
		} else if (event == CELL_NOTICE) {
			receive_sms(s, m);
		} else if (event == CELL_REPLY) {
			r.sms = sms_result(s, m);
			if (r.sms == CELL_WMS_ACCEPTED && m->message == CELL_WMS_REPORT)
				s->listening = s->enable_pending;
		} else {
			r.sms = cell_wms_expire(&s->sms, m->transaction);
			if (m->message == CELL_WMS_READ)
				wipe(&s->stored.reading, sizeof s->stored.reading);
		}
	} else if (source == CELL_VOICE) {
		if (event == CELL_LOST)
			cell_voice_reset(&s->voice);
		else if (event == CELL_NOTICE) {
			if (ready(s))
				cell_voice_update(&s->voice, m->message, m->tlvs, m->length);
		} else if (event == CELL_REPLY)
			r.voice = cell_voice_reply(&s->voice, m->transaction, m->message, m->tlvs, m->length);
		else
			r.voice = cell_voice_expire(&s->voice, m->transaction);
	}
	if (s->consumer.changed)
		s->consumer.changed(s->consumer.owner, &r);
}

static int can_send(void *context, enum cell_source source, uint16_t tid, uint16_t message)
{
	const struct cell_service *s = context;
	if (source == CELL_NAS || source == CELL_UIM || source == CELL_IMSA)
		return !s->suspended;
	if (!ready(s))
		return 0;
	if (source == CELL_WMS && message == CELL_WMS_READ) {
		const struct cell_stored_state *q = &s->stored;
		if (!q->now || !s->listening)
			return 0;
		uint64_t now = q->now(s->consumer.owner);
		if (now < q->last || !fresh(&q->reading, now, q->lifetime))
			return 0;
	}
	if (source == CELL_WMS)
		return s->sms.waiting == tid && s->sms.message == message &&
		       (message != CELL_WMS_SEND || cell_sms_ready(&s->link->status));
	if (source != CELL_VOICE || s->voice.waiting != tid || s->voice.message != message)
		return 0;
	if (message != CELL_VOICE_DIAL)
		return 1;
	struct cell_voice_capability cap = cell_voice_service(&s->link->status);
	return cap.ims || cap.circuit;
}

int cell_service_open(struct cell_service *s, struct cell_link *link, struct cell_mpss *m,
		      const struct cell_consumer *consumer)
{
	if (!s || s->link || !link || !consumer || !consumer->owner || !consumer->changed ||
	    (m && &m->link != link) || !!consumer->receipts != !!consumer->capacity ||
	    consumer->capacity > SIZE_MAX / sizeof s->single)
		return -1;
	s->control.notify = changed;
	s->control.can_send = can_send;
	s->control.context = s;
	if (m ? cell_mpss_control(m, &s->control) : cell_control_attach(link, &s->control))
		return -1;
	s->consumer = *consumer;
	if (!consumer->capacity) {
		s->consumer.receipts = &s->single;
		s->consumer.capacity = 1;
	}
	clear_receipts(s);
	s->link = link;
	s->mpss = m;
	return 0;
}

int cell_service_inbox(struct cell_service *s, const struct cell_inbox_config *config)
{
	if (!ready(s) || !config || s->sms.waiting || s->listening ||
	    (config->session && config->session != &s->sms))
		return -1;
	struct cell_inbox_config c = *config;
	c.session = &s->sms;
	return cell_inbox_init(&s->inbox, &c) ? 0 : -1;
}

void cell_service_pause(struct cell_service *s)
{
	if (!s || !s->link || s->suspended)
		return;
	s->suspended = 1;
	if (s->link->control == &s->control) {
		cell_control_lost(s->link, CELL_UIM);
		cell_control_lost(s->link, CELL_IMSA);
		cell_control_lost(s->link, CELL_NAS);
		cell_control_lost(s->link, CELL_WMS);
		cell_control_lost(s->link, CELL_VOICE);
	}
}

void cell_service_resume(struct cell_service *s)
{
	if (s && s->link)
		s->suspended = 0;
}

void cell_service_close(struct cell_service *s)
{
	if (!s || !s->link)
		return;
	cell_service_pause(s);
	if (s->mpss && s->mpss->control == &s->control)
		s->mpss->control = NULL;
	if (s->link->control == &s->control)
		s->link->control = NULL;
	cell_inbox_reset(&s->inbox);
	cell_wms_reset(&s->sms);
	clear_receipts(s);
	uint64_t sequence = s->notice_sequence;
	wipe(s, sizeof *s);
	s->notice_sequence = sequence;
}

static uint16_t submit_sms(struct cell_service *s, struct cell_wms_request *r)
{
	uint16_t tid = r->transaction;
	int rc = cell_control_submit(s->link, CELL_WMS, tid, r->message, r->body, r->length);
	wipe(r, sizeof *r);
	if (rc) {
		cell_wms_expire(&s->sms, tid);
		return 0;
	}
	return tid;
}

int cell_service_storage(struct cell_service *s, uint64_t (*now)(void *owner), uint64_t lifetime)
{
	if (!ready(s) || !s->consumer.incoming || !now || !lifetime || s->listening || s->sms.waiting)
		return -1;
	s->stored = (struct cell_stored_state){ .now = now, .last = now(s->consumer.owner), .lifetime = lifetime };
	return 0;
}

uint16_t cell_service_read_notice(struct cell_service *s, uint64_t ticket, int confirmed)
{
	if (!ready(s) || !s->listening || !ticket || confirmed != 1 || s->sms.waiting || s->sms.parts || s->count)
		return 0;
	reap(s);
	for (unsigned i = 0; i < CELL_STORED_SLOTS; i++) {
		struct cell_wms_notice *n = &s->stored.queue[i];
		if (n->token != ticket)
			continue;
		struct cell_wms_request r;
		if (!wms_read(&s->sms, n, cell_control_next(s->link, CELL_WMS), &r))
			return 0;
		s->stored.reading = *n;
		wipe(n, sizeof *n);
		uint16_t tid = submit_sms(s, &r);
		if (!tid)
			wipe(&s->stored.reading, sizeof s->stored.reading);
		return tid;
	}
	return 0;
}

static uint16_t submit_voice(struct cell_service *s, struct cell_voice_request *r)
{
	uint16_t tid = r->transaction;
	int rc = cell_control_submit(s->link, CELL_VOICE, tid, r->message, r->body, r->length);
	wipe(r, sizeof *r);
	if (rc) {
		cell_voice_expire(&s->voice, tid);
		return 0;
	}
	return tid;
}

static uint16_t next_segment(struct cell_service *s)
{
	struct cell_wms_request r;
	uint16_t tid = cell_control_next(s->link, CELL_WMS);
	if (!cell_wms_next(&s->sms, &s->link->status, tid, &r)) {
		cell_wms_reset(&s->sms);
		return 0;
	}
	return submit_sms(s, &r);
}

int cell_service_pump(struct cell_service *s)
{
	if (!s || !s->link)
		return -1;
	reap(s);
	if (s->sms.tracker)
		(void)cell_wms_expire_reports(&s->sms);
	if (s->inbox.config.session)
		(void)cell_inbox_expire(&s->inbox);
	if (!ready(s) || s->sms.waiting)
		return 0;
	if (s->count) {
		struct cell_wms_request r;
		uint16_t tid = cell_control_next(s->link, CELL_WMS);
		if (!wms_ack_next(&s->sms, s->consumer.receipts + s->head, tid, &r))
			return -1;
		s->head = (s->head + 1) % s->consumer.capacity;
		s->count--;
		return submit_sms(s, &r) ? 1 : -1;
	}
	if (s->sms.parts)
		return next_segment(s) ? 1 : -1;
	return 0;
}

uint16_t cell_service_watch(struct cell_service *s, enum cell_source source, uint16_t message, int enable)
{
	if (!ready(s))
		return 0;
	if (source == CELL_VOICE && message == CELL_VOICE_REGISTER) {
		struct cell_voice_request r;
		if (!cell_voice_watch(&s->voice, cell_control_next(s->link, source), enable, &r))
			return 0;
		return submit_voice(s, &r);
	}
	struct cell_wms_request r;
	if (source != CELL_WMS || (message == CELL_WMS_REPORT && enable &&
			   !s->consumer.incoming && !s->consumer.delivery && !s->inbox.config.session) ||
	    !cell_wms_watch(&s->sms, cell_control_next(s->link, source), message, enable, &r))
		return 0;
	if (message == CELL_WMS_REPORT) {
		s->enable_pending = (uint8_t)enable;
		if (!enable) {
			s->listening = 0;
			wipe(&s->stored, sizeof s->stored);
			cell_inbox_reset(&s->inbox);
			clear_receipts(s);
		}
	}
	return submit_sms(s, &r);
}

uint16_t cell_service_send(struct cell_service *s, const struct cell_sms_target *target,
			   const uint16_t *text, size_t units, struct cell_sms_tpdu *storage,
			   size_t slots, int confirmed)
{
	return cell_service_send_tracked(s, target, text, units, storage, slots, confirmed, NULL, 0);
}

uint16_t cell_service_send_tracked(struct cell_service *s, const struct cell_sms_target *target,
				   const uint16_t *text, size_t units, struct cell_sms_tpdu *storage,
				   size_t slots, int confirmed, struct cell_delivery_tracker *tracker, uint64_t job)
{
	if (!ready(s) || s->count || !s->link->remote[CELL_WMS] || !!tracker != !!job ||
	    (tracker && (!s->listening || !s->consumer.delivery)) ||
	    !cell_wms_begin(&s->sms, &s->link->status, target, text, units, storage, slots, confirmed) ||
	    (tracker && !cell_wms_request_reports(&s->sms, tracker, job)))
		return 0;
	return next_segment(s);
}

uint16_t cell_service_calls(struct cell_service *s)
{
	struct cell_voice_request r;
	if (!ready(s) || !cell_voice_refresh(&s->voice, cell_control_next(s->link, CELL_VOICE), &r))
		return 0;
	return submit_voice(s, &r);
}

uint16_t cell_service_dial(struct cell_service *s, const char *number, size_t length, int confirmed)
{
	struct cell_voice_request r;
	if (!ready(s) || !cell_voice_dial(&s->voice, &s->link->status, number, length, confirmed,
					   cell_control_next(s->link, CELL_VOICE), &r))
		return 0;
	return submit_voice(s, &r);
}

uint16_t cell_service_action(struct cell_service *s, uint64_t revision, uint8_t id,
			     uint16_t message, int confirmed)
{
	struct cell_voice_request r;
	if (!ready(s) || !cell_voice_action(&s->voice, revision, id, message, confirmed,
					     cell_control_next(s->link, CELL_VOICE), &r))
		return 0;
	return submit_voice(s, &r);
}
