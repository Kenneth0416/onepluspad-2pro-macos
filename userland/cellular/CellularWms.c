/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularWmsInternal.h"

/* Wire definitions only: libqmi 1cad4859, qmi-service-wms.json lines
 * 30-116, 135-243, 506-564, 757-798 and qmi-enums-wms.h. */
enum { WCDMA = 1, GSM_POINT_TO_POINT = 6, ACK_REQUIRED = 0, ACK_NOT_REQUIRED = 1 };
struct field {
	const uint8_t *data;
	uint16_t length;
};
struct fields {
	struct field tag[0x17];
};

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static void put16(uint8_t *p, uint16_t n)
{
	p[0] = (uint8_t)n;
	p[1] = (uint8_t)(n >> 8);
}

/* Reject any ambiguity before interpreting the first TLV. */
static int parse(const uint8_t *p, size_t length, struct fields *fields)
{
	uint8_t seen[32] = { 0 };

	if (!p || !length || length > UINT16_MAX)
		return 0;
	while (length) {
		if (length < 3)
			return 0;
		uint8_t tag = p[0], mask = 1u << (tag % 8);
		uint16_t n = get16(p + 1);
		if (n > length - 3 || (seen[tag / 8] & mask))
			return 0;
		seen[tag / 8] |= mask;
		if (tag < sizeof fields->tag / sizeof fields->tag[0])
			fields->tag[tag] = (struct field){ p + 3, n };
		p += 3 + n;
		length -= 3 + n;
	}
	return 1;
}

static void clear(void *data, size_t size)
{
	volatile uint8_t *p = data;
	while (size--)
		*p++ = 0;
}

/* The provider owns time and memory. A clock reversal invalidates all
 * associations. Expiry is anchored at the job, never at its last report. */
size_t cell_wms_expire_reports(struct cell_wms *w)
{
	struct cell_delivery_tracker *t = w ? w->tracker : NULL;
	if (!t)
		return 0;
	uint64_t now = t->now(t->context);
	size_t count = 0;
	for (size_t i = 0; i < t->capacity; i++) {
		struct cell_delivery_entry *e = t->entries + i;
		if (e->job && (now < t->last || now - e->start >= t->lifetime)) {
			clear(e, sizeof *e);
			count++;
		}
	}
	t->last = now < t->last ? UINT64_MAX : now;
	return count;
}

static struct cell_delivery_entry *current_part(struct cell_wms *w)
{
	if (!w->job)
		return NULL;
	cell_wms_expire_reports(w);
	struct cell_delivery_tracker *t = w->tracker;
	for (size_t i = 0; i < t->capacity; i++) {
		struct cell_delivery_entry *e = t->entries + i;
		if (e->job == w->job && e->sequence == w->accepted + 1)
			return e;
	}
	return NULL;
}

static void end_send(struct cell_wms *w)
{
	if (w->job) {
		struct cell_delivery_tracker *t = w->tracker;
		for (size_t i = 0; i < t->capacity; i++) {
			struct cell_delivery_entry *e = t->entries + i;
			if (e->job == w->job && !e->accepted)
				e->state = CELL_DELIVERY_UNCONFIRMED;
		}
		w->job = 0;
	}
	if (w->parts) {
		clear(w->parts, w->count * sizeof *w->parts);
		w->parts = NULL;
	}
}

static void invalidate_receipt(struct cell_wms *w)
{
	w->ack_pending = w->ack_has_ims = w->ack_ims = 0;
	w->ack_id = 0;
	if (w->receipt != UINT64_MAX)
		w->receipt++;
}

void cell_wms_reset(struct cell_wms *w)
{
	if (!w)
		return;
	end_send(w);
	if (w->tracker) {
		struct cell_delivery_tracker *t = w->tracker;
		clear(t->entries, t->capacity * sizeof *t->entries);
		t->owner = NULL;
		t->last = 0;
	}
	invalidate_receipt(w);
	*w = (struct cell_wms){ .receipt = w->receipt };
}

size_t cell_wms_begin(struct cell_wms *w, const struct cell_status *status,
		      const struct cell_sms_target *target, const uint16_t *text, size_t units,
		      struct cell_sms_tpdu *parts, size_t capacity, int confirmed)
{
	if (!w || w->waiting || w->parts || confirmed != 1 || !parts || !cell_sms_ready(status))
		return 0;
	size_t n = cell_sms_encode(target, text, units, parts, capacity);
	if (!n)
		return 0;
	w->parts = parts;
	w->count = n;
	w->accepted = 0;
	w->has_message_id = 0;
	w->error = w->message_id = 0;
	return n;
}

int cell_wms_request_reports(struct cell_wms *w, struct cell_delivery_tracker *t, uint64_t job)
{
	if (!w || !w->parts || w->waiting || w->accepted || w->job)
		return 0;
	if (!job || !t || !t->now || !t->lifetime || !t->entries || t->capacity < w->count ||
	    t->capacity > SIZE_MAX / sizeof *t->entries || (t->owner && t->owner != w) ||
	    (w->tracker && w->tracker != t) || (t->owner && !w->tracker))
		goto cancel;
	if (!t->owner) {
		clear(t->entries, t->capacity * sizeof *t->entries);
		t->owner = w;
		w->tracker = t;
	}
	cell_wms_expire_reports(w);
	if (!t->last || t->last == UINT64_MAX)
		goto cancel;

	const uint8_t *p = w->parts[0].data;
	uint8_t address[10] = { 0 };
	if (p[2] < 2 || p[2] > 15 || p[3] != 0x91)
		goto cancel;
	__builtin_memcpy(address, p + 2, 2 + (p[2] + 1) / 2);
	size_t free_slots = 0;
	for (size_t i = 0; i < t->capacity; i++) {
		struct cell_delivery_entry *e = t->entries + i;
		if (!e->job)
			free_slots++;
		else if (e->job == job || ((uint8_t)(e->mr - p[1]) < w->count &&
			 !__builtin_memcmp(e->recipient, address, sizeof address)))
			goto cancel;
	}
	if (free_slots < w->count)
		goto cancel;
	/* TS 23.040 §§9.2.3.5,6,24.1. Reserve each segment's MR including
	 * 255 -> 0 wrap. No reuse for this address while a report may arrive. */
	size_t next = 0;
	for (size_t i = 0; next < w->count; i++) {
		struct cell_delivery_entry *e = t->entries + i;
		if (e->job)
			continue;
		*e = (struct cell_delivery_entry){ .job = job, .start = t->last,
			.sequence = next + 1, .count = w->count, .mr = (uint8_t)(p[1] + next),
			.state = CELL_DELIVERY_PENDING };
		__builtin_memcpy(e->recipient, address, sizeof address);
		next++;
	}
	w->job = job;
	return 1;
cancel:
	end_send(w);
	return 0;
}

static int available(const struct cell_wms *w, uint16_t tx, struct cell_wms_request *out)
{
	return w && out && !w->waiting && tx && tx != w->last_transaction;
}

static void prepare(struct cell_wms *w, uint16_t tx, uint16_t message, struct cell_wms_request *out)
{
	*out = (struct cell_wms_request){ .transaction = tx, .message = message };
	w->waiting = tx;
	w->message = message;
	w->error = w->message_id = 0;
	w->has_message_id = 0;
}

int cell_wms_next(struct cell_wms *w, const struct cell_status *status,
		  uint16_t tx, struct cell_wms_request *out)
{
	if (!available(w, tx, out) || !w->parts || w->accepted >= w->count)
		return 0;
	struct cell_sms_tpdu *p = w->parts + w->accepted;
	if (!cell_sms_ready(status) || !p->length || p->length > sizeof p->data ||
	    p->data[0] != (w->count == 1 ? 1 : 0x41)) {
		end_send(w);
		return 0;
	}
	/* Raw Send takes a complete 3GPP PDU. Zero selects the default SMSC.
	 * ModemManager 2c0ecd73 mm-sms-qmi.c:394-426, mm-sms-part-3gpp.c:920. */
	_Static_assert(sizeof out->body >= 7 + sizeof p->data, "Raw Send TLV size");
	prepare(w, tx, CELL_WMS_SEND, out);
	out->body[0] = 1;
	put16(out->body + 1, (uint16_t)(4 + p->length));
	out->body[3] = GSM_POINT_TO_POINT;
	put16(out->body + 4, (uint16_t)(1 + p->length));
	out->body[6] = 0;
	__builtin_memcpy(out->body + 7, p->data, p->length);
	if (w->job) {
		struct cell_delivery_entry *e = current_part(w);
		out->body[7] |= 0x20; /* TP-SRR */
		if (e) {
			size_t address = 2 + (e->recipient[0] + 1) / 2;
			if (e->mr == p->data[1] && !__builtin_memcmp(e->recipient, p->data + 2, address))
				e->sent = w->tracker->last;
		}
	}
	out->length = 7 + p->length;
	clear(p, sizeof *p);
	return 1;
}

/* libqmi 1cad4859 qmi-service-wms.json:50-116,276-320. A notification
 * and a Raw Read use different TLVs. Never infer the RAT for a stored SMS. */
int wms_location(const uint8_t *body, size_t length, struct cell_wms_notice *notice)
{
	struct fields fields = { 0 };
	const struct field *f = fields.tag;
	if (!notice || !parse(body, length, &fields) || f[2].data || f[0x11].data ||
	    f[0x10].length != 5 || f[0x10].data[0] > 1 ||
	    f[0x12].length != 1 || f[0x12].data[0] != WCDMA ||
	    (f[0x16].data && (f[0x16].length != 1 || f[0x16].data[0] > 1)))
		return 0;
	const uint8_t *p = f[0x10].data;
	*notice = (struct cell_wms_notice){
		.storage = p[0], .index = get16(p + 1) | (uint32_t)get16(p + 3) << 16,
		.has_ims = !!f[0x16].data, .ims = f[0x16].data ? f[0x16].data[0] : 0
	};
	return notice->index != UINT32_MAX;
}

int wms_read(struct cell_wms *w, const struct cell_wms_notice *n, uint16_t tx,
	     struct cell_wms_request *out)
{
	if (!available(w, tx, out) || !n || !n->token || n->storage > 1 || w->parts)
		return 0;
	prepare(w, tx, CELL_WMS_READ, out);
	uint8_t *b = out->body;
	b[0] = 1;
	b[1] = 5;
	b[3] = n->storage;
	put16(b + 4, (uint16_t)n->index);
	put16(b + 6, (uint16_t)(n->index >> 16));
	b[8] = 0x10;
	b[9] = 1;
	b[11] = WCDMA;
	out->length = 12;
	if (n->has_ims) {
		b[12] = 0x11;
		b[13] = 1;
		b[15] = n->ims;
		out->length += 4;
	}
	return 1;
}

static int read_result(const struct field *f, struct cell_wms_event *e)
{
	if (!e || f[1].length < 6)
		return 0;
	/* Only MT_NOT_READ. Raw Read includes an SMSC unlike Transfer Route.
	 * Skip it without exposing or retaining it. Reject submit, report and
	 * broadcast formats even if a modem recycled the slot. */
	const uint8_t *p = f[1].data;
	size_t n = get16(p + 2);
	if (p[0] != 1 || p[1] != GSM_POINT_TO_POINT || n != f[1].length - 4u ||
	    p[4] > 12 || p[4] == 1 || (p[4] && !(p[5] & 0x80)) || n <= p[4] + 1u)
		return 0;
	n -= 1u + p[4];
	if (n > sizeof e->part.data)
		return 0;
	*e = (struct cell_wms_event){ .kind = CELL_WMS_DELIVER };
	__builtin_memcpy(e->part.data, p + 5 + p[4], n);
	e->part.length = n;
	if (!cell_sms_part(&e->part, &e->count, &e->sequence)) {
		clear(e, sizeof *e);
		return 0;
	}
	return 1;
}

int cell_wms_watch(struct cell_wms *w, uint16_t tx, uint16_t message, int enable,
		   struct cell_wms_request *out)
{
	if (!available(w, tx, out) || w->parts || (enable != 0 && enable != 1) ||
	    (message != CELL_WMS_REPORT && message != CELL_WMS_REGISTER))
		return 0;
	prepare(w, tx, message, out);
	out->body[0] = message == CELL_WMS_REPORT ? 0x10 : 0x11;
	out->body[1] = 1;
	out->body[3] = (uint8_t)enable;
	out->length = 4;
	if (!enable && message == CELL_WMS_REPORT)
		invalidate_receipt(w);
	return 1;
}

enum cell_wms_result cell_wms_expire(struct cell_wms *w, uint16_t tx)
{
	if (!w || !tx || tx != w->waiting)
		return CELL_WMS_IGNORED;
	w->last_transaction = tx;
	w->waiting = 0;
	if (w->message == CELL_WMS_SEND)
		end_send(w);
	return CELL_WMS_EXPIRED;
}

enum cell_wms_result cell_wms_reply(struct cell_wms *w, uint16_t tx, uint16_t message,
				    const uint8_t *body, size_t length)
{
	return wms_complete(w, tx, message, body, length, NULL);
}

enum cell_wms_result wms_complete(struct cell_wms *w, uint16_t tx, uint16_t message,
				   const uint8_t *body, size_t length, struct cell_wms_event *event)
{
	struct fields fields = { 0 };
	const struct field *f = fields.tag;
	enum cell_wms_result result = CELL_WMS_INVALID;

	if (!w || !tx || tx != w->waiting || message != w->message)
		return CELL_WMS_IGNORED;
	w->last_transaction = tx;
	w->waiting = 0;
	if (!parse(body, length, &fields) || f[2].length != 4)
		goto done;
	uint16_t failed = get16(f[2].data), error = get16(f[2].data + 2);
	if (failed > 1 || failed != !!error)
		goto done;
	if (failed) {
		w->error = error;
		result = CELL_WMS_REFUSED;
		goto done;
	}
	if (message == CELL_WMS_SEND) {
		/* Message ID is optional, even on success. Failure causes
		 * alongside success would make advancing to the next part unsafe. */
		if (f[0x10].data || f[0x11].data || f[0x12].data || f[0x13].data ||
		    (f[1].data && f[1].length != 2))
			goto done;
		if (f[1].data) {
			w->message_id = get16(f[1].data);
			w->has_message_id = 1;
		}
		/* ModemManager 2c0ecd73 mm-sms-qmi.c:366-368 uses Message ID
		 * as the reference. Do not assume a missing or truncated ID. */
		struct cell_delivery_entry *e = current_part(w);
		if (e) {
			if (e->sent && e->state == CELL_DELIVERY_PENDING &&
			    w->has_message_id && w->message_id == e->mr)
				e->accepted = w->tracker->last;
			else {
				e->state = CELL_DELIVERY_UNCONFIRMED;
				/* A rewritten reference may alias another segment. */
				for (size_t i = 0; i < w->tracker->capacity; i++) {
					struct cell_delivery_entry *other = w->tracker->entries + i;
					if (other->job && w->has_message_id && other->mr == w->message_id &&
					    !__builtin_memcmp(other->recipient, e->recipient, sizeof e->recipient) &&
					    (other->state == CELL_DELIVERY_PENDING || other->state == CELL_DELIVERY_RETRYING)) {
						other->accepted = 0;
						other->state = CELL_DELIVERY_UNCONFIRMED;
					}
				}
			}
		}
		if (++w->accepted < w->count)
			return CELL_WMS_MORE;
	} else if (message == CELL_WMS_READ) {
		if (!read_result(f, event))
			goto done;
	} else if (message == CELL_WMS_ACK && f[0x10].data) {
		goto done;
	}
	result = CELL_WMS_ACCEPTED;
done:
	if (message == CELL_WMS_SEND)
		end_send(w);
	return result;
}

enum cell_wms_kind cell_wms_event(uint16_t message, const uint8_t *body, size_t length,
				  struct cell_wms_event *event)
{
	struct fields fields = { 0 };
	const struct field *f = fields.tag;
	if (!event)
		return CELL_WMS_NONE;
	*event = (struct cell_wms_event){ 0 };
	if (!parse(body, length, &fields) || f[2].data)
		return CELL_WMS_NONE;
	if (message == CELL_WMS_TRANSPORT) {
		if (f[1].length != 1 || f[1].data[0] > 4)
			return CELL_WMS_NONE;
		event->transport = (enum cell_sms_transport)(f[1].data[0] + 1);
		return event->kind = CELL_WMS_STATUS;
	}
	if (message != CELL_WMS_REPORT || f[0x13].data || f[0x14].data ||
	    (f[0x12].data && (f[0x12].length != 1 || f[0x12].data[0] != WCDMA)) ||
	    (f[0x16].data && (f[0x16].length != 1 || f[0x16].data[0] > 1)))
		return CELL_WMS_NONE;
	if (f[0x10].data) {
		if (f[0x11].data || f[0x10].length != 5 || f[0x10].data[0] > 1)
			return CELL_WMS_NONE;
		return event->kind = CELL_WMS_STORED;
	}

	/* Transfer Route carries the TPDU directly, without an SMSC prefix.
	 * ModemManager 2c0ecd73 mm-broadband-modem-qmi.c:7795-7800,8300-8307
	 * and mm-sms-part-3gpp.c:419-448. */
	const uint8_t *p = f[0x11].data;
	if (f[0x11].length < 8 || p[0] > ACK_NOT_REQUIRED || p[5] != GSM_POINT_TO_POINT)
		return CELL_WMS_NONE;
	uint16_t n = get16(p + 6);
	if (n != f[0x11].length - 8 || n > sizeof event->part.data)
		return CELL_WMS_NONE;
	__builtin_memcpy(event->part.data, p + 8, n);
	event->part.length = n;
	if (cell_sms_part(&event->part, &event->count, &event->sequence))
		event->kind = CELL_WMS_DELIVER;
	else if (cell_sms_report(&event->part, &event->report)) {
		event->kind = CELL_WMS_RECEIPT;
		clear(&event->part, sizeof event->part);
	} else {
		clear(event, sizeof *event);
		return CELL_WMS_NONE;
	}
	event->transaction_id = get16(p + 1) | (uint32_t)get16(p + 3) << 16;
	event->ack_required = p[0] == ACK_REQUIRED;
	if (f[0x16].data) {
		event->has_ims = 1;
		event->ims = f[0x16].data[0];
	}
	return event->kind;
}

enum cell_wms_kind cell_wms_receive(struct cell_wms *w, uint16_t message,
				    const uint8_t *body, size_t length, struct cell_wms_event *event)
{
	if (!w)
		return CELL_WMS_NONE;
	if (message == CELL_WMS_REPORT)
		invalidate_receipt(w);
	enum cell_wms_kind kind = cell_wms_event(message, body, length, event);
	if ((kind == CELL_WMS_RECEIPT || (kind == CELL_WMS_DELIVER && event->ack_required)) &&
	    w->receipt != UINT64_MAX) {
		w->ack_pending = event->ack_required;
		w->ack_id = event->transaction_id;
		w->ack_has_ims = event->has_ims;
		w->ack_ims = event->ims;
		event->owner = w;
		event->receipt = w->receipt;
	}
	return kind;
}

int wms_take(struct cell_wms *w, const struct cell_wms_event *event, struct cell_wms_receipt *out)
{
	if (!w || !event || !w->ack_pending || event->owner != w || event->receipt != w->receipt ||
	    (event->kind != CELL_WMS_DELIVER && event->kind != CELL_WMS_RECEIPT) ||
	    !event->ack_required || event->transaction_id != w->ack_id)
		return 0;
	if (out)
		*out = (struct cell_wms_receipt){ w, w->ack_id, w->ack_has_ims, w->ack_ims };
	invalidate_receipt(w);
	return !!out;
}

int wms_ack_next(struct cell_wms *w, struct cell_wms_receipt *ack, uint16_t tx,
		 struct cell_wms_request *out)
{
	if (!available(w, tx, out) || !ack || ack->owner != w)
		return 0;
	prepare(w, tx, CELL_WMS_ACK, out);
	out->body[0] = 1;
	out->body[1] = 6;
	put16(out->body + 3, (uint16_t)ack->id);
	put16(out->body + 5, (uint16_t)(ack->id >> 16));
	out->body[7] = WCDMA;
	out->body[8] = 1;
	out->length = 9;
	if (ack->has_ims) {
		out->body[9] = 0x12;
		out->body[10] = 1;
		out->body[12] = ack->ims;
		out->length = 13;
	}
	clear(ack, sizeof *ack);
	return 1;
}

int cell_wms_ack(struct cell_wms *w, const struct cell_wms_event *event, int accepted,
		 uint16_t tx, struct cell_wms_request *out)
{
	struct cell_wms_receipt ack;
	if (accepted != 1)
		return wms_take(w, event, NULL);
	return available(w, tx, out) && !w->parts && wms_take(w, event, &ack) &&
	       wms_ack_next(w, &ack, tx, out);
}

/* TS 23.040 §9.2.3.15: only zero confirms receipt by the SME. The
 * forwarded-but-unconfirmed and replaced cases are both terminal. */
static enum cell_delivery_state delivery_state(uint8_t st)
{
	if (!st)
		return CELL_DELIVERY_RECEIVED;
	if (st == 1 || st == 2 || (st >= 0x10 && st < 0x20))
		return CELL_DELIVERY_UNCONFIRMED;
	if ((st >= 0x20 && st <= 0x25) || (st >= 0x30 && st < 0x40))
		return CELL_DELIVERY_RETRYING;
	return CELL_DELIVERY_FAILED;
}

static enum cell_delivery_state overall(const struct cell_delivery_tracker *t, uint64_t job, unsigned count)
{
	unsigned parts = 0, retrying = 0, pending = 0, uncertain = 0;
	for (size_t i = 0; i < t->capacity; i++) {
		const struct cell_delivery_entry *e = t->entries + i;
		if (e->job != job)
			continue;
		parts++;
		if (e->state == CELL_DELIVERY_FAILED)
			return CELL_DELIVERY_FAILED;
		uncertain |= e->state == CELL_DELIVERY_UNCONFIRMED;
		retrying |= e->state == CELL_DELIVERY_RETRYING;
		pending |= e->state != CELL_DELIVERY_RECEIVED;
	}
	if (parts != count)
		return CELL_DELIVERY_UNKNOWN;
	if (uncertain)
		return CELL_DELIVERY_UNCONFIRMED;
	if (retrying)
		return CELL_DELIVERY_RETRYING;
	return pending ? CELL_DELIVERY_PENDING : CELL_DELIVERY_RECEIVED;
}

int cell_wms_match(struct cell_wms *w, const struct cell_wms_event *event,
		   struct cell_delivery_result *result)
{
	if (!result)
		return 0;
	*result = (struct cell_delivery_result){ 0 };
	if (!w || !w->tracker || !event || event->kind != CELL_WMS_RECEIPT || event->owner != w ||
	    !event->receipt || event->receipt != w->receipt || event->transaction_id != w->ack_id)
		return 0;
	cell_wms_expire_reports(w);
	const struct cell_sms_report *r = &event->report;
	struct cell_delivery_tracker *t = w->tracker;
	struct cell_delivery_entry *e = NULL;
	for (size_t i = 0; i < t->capacity; i++) {
		struct cell_delivery_entry *item = t->entries + i;
		if (item->job && item->mr == r->mr &&
		    !__builtin_memcmp(item->recipient, r->recipient, sizeof r->recipient)) {
			if (e)
				return 0;
			e = item;
		}
	}
	/* No TP-SCTS is exposed by Raw Send. Bound it by the two local
	 * observations and require the same value on all subsequent updates. */
	if (!e || !e->accepted || r->submitted < e->sent || r->submitted > e->accepted ||
	    r->discharged > t->last || r->discharged < e->discharged ||
	    (e->submitted && e->submitted != r->submitted))
		return 0;
	int duplicate = e->discharged == r->discharged && e->status == r->status;
	if (!duplicate && e->submitted && e->state != CELL_DELIVERY_RETRYING)
		return 0;
	e->submitted = r->submitted;
	e->discharged = r->discharged;
	e->status = r->status;
	e->state = delivery_state(r->status);
	*result = (struct cell_delivery_result){
		.job = e->job, .sequence = e->sequence, .count = e->count, .status = e->status,
		.part = e->state, .overall = overall(t, e->job, e->count), .duplicate = duplicate
	};
	return 1;
}
