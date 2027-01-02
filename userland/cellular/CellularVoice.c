/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularVoice.h"

/* Wire definitions only: libqmi 1cad4859 qmi-service-voice.json:22-49,
 * 125-309, qmi-enums-voice.h:62-146. Only the call list and result are
 * consumed. Remote party TLVs are skipped without decoding or copying. */
struct field {
	const uint8_t *data;
	uint16_t length;
};

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static int fields(const uint8_t *p, size_t n, struct field *out)
{
	uint8_t seen[32] = { 0 };
	if (!p || !n || n > UINT16_MAX)
		return 0;
	while (n) {
		if (n < 3)
			return 0;
		uint8_t tag = p[0], bit = 1u << (tag % 8);
		unsigned length = le16(p + 1);
		if ((seen[tag / 8] & bit) || length > n - 3)
			return 0;
		seen[tag / 8] |= bit;
		if (tag == 1 || tag == 2 || tag == 0x10)
			out[tag] = (struct field){ p + 3, (uint16_t)length };
		n -= 3 + length;
		p += 3 + length;
	}
	return 1;
}

struct cell_voice_capability cell_voice_service(const struct cell_status *s)
{
	struct cell_voice_capability c = { 0 };
	if (!s)
		return c;
	if (s->source[CELL_IMSA] == CELL_VALID)
		c.voice = s->ims.voice;
	if (s->source[CELL_IMS_REG] == CELL_VALID)
		c.registration = s->ims_registration.state;
	c.registered = s->source[CELL_UIM] == CELL_VALID && s->sim == SIM_READY &&
		       s->source[CELL_NAS] == CELL_VALID && s->serving.registration == REG_REGISTERED;
	c.circuit = c.registered && s->serving.circuit == PS_ATTACHED &&
		    (s->serving.radios & (RAT_GSM | RAT_UMTS));
	c.ims = c.registered && c.voice == IMS_AVAILABLE && c.registration == IMS_REGISTERED &&
		(!s->ims.voice_access || !s->ims_registration.access ||
		 s->ims.voice_access == s->ims_registration.access);
	return c;
}

enum cell_voice_path cell_voice_path_for_call(const struct cell_voice *v, const struct cell_status *s,
					      uint64_t revision, uint8_t id)
{
	if (!v || !s || !id || !revision || !v->valid || v->blocked || v->revision != revision ||
	    v->count != 1 || v->calls[0].id != id || v->calls[0].state != CALL_ACTIVE)
		return CELL_MEDIA_NONE;
	const struct cell_voice_call *a = v->calls;
	struct cell_voice_capability cap = cell_voice_service(s);
	if (a->type == CALL_VOICE && cap.circuit &&
	    ((a->mode == CALL_GSM && (s->serving.radios & RAT_GSM)) ||
	     (a->mode == CALL_UMTS && (s->serving.radios & RAT_UMTS))))
		return CELL_MEDIA_CIRCUIT;
	if (a->type == CALL_VOICE_IP && a->mode == CALL_LTE && cap.ims &&
	    s->ims.voice_access == ACCESS_WWAN && s->ims_registration.access == ACCESS_WWAN &&
	    s->serving.packet == PS_ATTACHED && (s->serving.radios & RAT_LTE))
		return CELL_MEDIA_VOLTE;
	return CELL_MEDIA_NONE;
}

static void clear_calls(struct cell_voice *v)
{
	v->count = v->blocked = v->valid = 0;
	__builtin_memset(v->calls, 0, sizeof v->calls);
}

static void invalidate(struct cell_voice *v)
{
	if (v->revision != UINT64_MAX)
		v->revision++;
	clear_calls(v);
}

void cell_voice_reset(struct cell_voice *v)
{
	if (!v)
		return;
	invalidate(v);
	*v = (struct cell_voice){ .revision = v->revision };
}

static int snapshot(struct cell_voice *v, const struct field *list)
{
	uint32_t seen[8] = { 0 };
	if (!list->length || list->length != 1u + 7u * list->data[0] || v->revision == UINT64_MAX)
		return 0;
	for (unsigned i = 0; i < list->data[0]; i++) {
		const uint8_t *p = list->data + 1 + i * 7;
		uint8_t id = p[0], state = p[1], type = p[2], direction = p[3];
		uint32_t bit = 1u << (id % 32);
		if (!id || (seen[id / 32] & bit)) {
			clear_calls(v);
			return 0;
		}
		seen[id / 32] |= bit;
		if (state == CALL_ENDED)
			continue;
		/* Keep non-ordinary, multiparty and unknown calls out of the
		 * action list, and never mistake their presence for idle. */
		if ((type != 0 && type != 2) || !state || state >= CALL_STATES ||
		    (direction != CELL_VOICE_MO && direction != CELL_VOICE_MT) || p[5] || p[6] > 1) {
			v->blocked = 1;
			continue;
		}
		v->calls[v->count++] = (struct cell_voice_call){
			id, state, type == 2 ? CALL_VOICE_IP : CALL_VOICE, direction,
			p[4] < CALL_MODES ? p[4] : CALL_MODE_UNKNOWN
		};
	}
	v->valid = 1;
	return 1;
}

int cell_voice_update(struct cell_voice *v, uint16_t message, const uint8_t *body, size_t length)
{
	struct field f[17] = { 0 };
	if (!v || message != CELL_VOICE_STATUS)
		return 0;
	invalidate(v);
	if (!fields(body, length, f) || f[2].data)
		return 0;
	return snapshot(v, &f[1]);
}

static int available(const struct cell_voice *v, uint16_t tx, struct cell_voice_request *out)
{
	return v && out && !v->waiting && tx && tx != v->last_transaction;
}

static void prepare(struct cell_voice *v, uint16_t tx, uint16_t message, struct cell_voice_request *out)
{
	*out = (struct cell_voice_request){ .transaction = tx, .message = message };
	v->started = v->revision;
	v->message = message;
	v->waiting = tx;
	v->reply_id = v->target = 0;
	v->error = 0;
}

int cell_voice_watch(struct cell_voice *v, uint16_t tx, int enable, struct cell_voice_request *out)
{
	if (!available(v, tx, out) || (enable != 0 && enable != 1))
		return 0;
	if (!enable)
		invalidate(v);
	prepare(v, tx, CELL_VOICE_REGISTER, out);
	out->body[0] = 0x13;
	out->body[1] = 1;
	out->body[3] = (uint8_t)enable;
	out->length = 4;
	return 1;
}

int cell_voice_refresh(struct cell_voice *v, uint16_t tx, struct cell_voice_request *out)
{
	if (!available(v, tx, out))
		return 0;
	prepare(v, tx, CELL_VOICE_REFRESH, out);
	return 1;
}

int cell_voice_dial(struct cell_voice *v, const struct cell_status *status, const char *e164, size_t length,
		    int confirmed, uint16_t tx, struct cell_voice_request *out)
{
	/* Ordinary international numbers only. Exclude short codes, dialing
	 * modifiers, MMI and supplementary service strings. */
	if (!available(v, tx, out) || confirmed != 1 || !v->valid || v->blocked || v->count ||
	    !e164 || length < 8 || length > 16 || e164[0] != '+' || e164[1] == '0')
		return 0;
	struct cell_voice_capability c = cell_voice_service(status);
	if (!c.circuit && !c.ims)
		return 0;
	for (size_t i = 1; i < length; i++)
		if (e164[i] < '0' || e164[i] > '9')
			return 0;
	invalidate(v);
	prepare(v, tx, CELL_VOICE_DIAL, out);
	out->body[0] = 1;
	out->body[1] = (uint8_t)length;
	__builtin_memcpy(out->body + 3, e164, length);
	out->length = 3 + length;
	return 1;
}

int cell_voice_action(struct cell_voice *v, uint64_t revision, uint8_t id, uint16_t message,
		      int confirmed, uint16_t tx, struct cell_voice_request *out)
{
	if (!available(v, tx, out) || confirmed != 1 || !v->valid || v->blocked || v->revision != revision ||
	    (message != CELL_VOICE_ANSWER && message != CELL_VOICE_END))
		return 0;
	for (unsigned i = 0; i < v->count; i++) {
		const struct cell_voice_call *call = &v->calls[i];
		if (call->id != id)
			continue;
		uint8_t state = call->state;
		int incoming = call->direction == CELL_VOICE_MT && (state == CALL_INCOMING || state == CALL_WAITING);
		int outgoing = call->direction == CELL_VOICE_MO &&
			       (state == CALL_ORIGINATING || state == CALL_CONTROL || state == CALL_ALERTING);
		if (!incoming && (message == CELL_VOICE_ANSWER ||
		    (!outgoing && state != CALL_ACTIVE && state != CALL_HELD)))
			return 0;
		invalidate(v);
		prepare(v, tx, message, out);
		v->target = id;
		out->body[0] = 1;
		out->body[1] = 1;
		out->body[3] = id;
		out->length = 4;
		return 1;
	}
	return 0;
}

enum cell_voice_result cell_voice_expire(struct cell_voice *v, uint16_t tx)
{
	if (!v || !tx || tx != v->waiting)
		return CELL_VOICE_IGNORED;
	v->last_transaction = tx;
	v->waiting = 0;
	if (v->message == CELL_VOICE_REFRESH && v->revision == v->started)
		invalidate(v);
	return CELL_VOICE_EXPIRED;
}

enum cell_voice_result cell_voice_reply(struct cell_voice *v, uint16_t tx, uint16_t message,
					const uint8_t *body, size_t length)
{
	struct field f[17] = { 0 };
	if (!v || !tx || tx != v->waiting || message != v->message)
		return CELL_VOICE_IGNORED;
	v->last_transaction = tx;
	v->waiting = 0;
	if (message == CELL_VOICE_REFRESH) {
		/* A later indication already supplied or invalidated this snapshot. */
		if (v->started != v->revision)
			return CELL_VOICE_SUPERSEDED;
		invalidate(v);
	}
	if (!fields(body, length, f) || f[2].length != 4)
		return CELL_VOICE_INVALID;
	uint16_t failed = le16(f[2].data), error = le16(f[2].data + 2);
	if (failed > 1 || failed != !!error)
		return CELL_VOICE_INVALID;
	if (failed) {
		v->error = error;
		return CELL_VOICE_REFUSED;
	}
	if (message == CELL_VOICE_REFRESH)
		return snapshot(v, &f[0x10]) ? CELL_VOICE_ACCEPTED : CELL_VOICE_INVALID;
	if (message == CELL_VOICE_REGISTER)
		return CELL_VOICE_ACCEPTED;
	/* Dial must establish an ID. Answer and End already name a call.
	 * A returned ID must agree. Do not fabricate a connected/ended state. */
	if (f[0x10].data) {
		if (f[0x10].length != 1 || !f[0x10].data[0] ||
		    (v->target && f[0x10].data[0] != v->target))
			return CELL_VOICE_INVALID;
		v->reply_id = f[0x10].data[0];
	} else if (message == CELL_VOICE_DIAL) {
		return CELL_VOICE_INVALID;
	}
	return CELL_VOICE_ACCEPTED;
}
