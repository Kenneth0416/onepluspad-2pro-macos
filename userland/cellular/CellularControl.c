/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularControl.h"

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static void clear_bytes(uint8_t *p, size_t n)
{
	volatile uint8_t *dst = p;
	while (n--)
		*dst++ = 0;
}

struct cell_action *cell_action_for(struct cell_control *c, unsigned source)
{
	if (!c)
		return NULL;
	switch (source) {
	case CELL_NAS: return &c->active[0];
	case CELL_WMS: return &c->active[1];
	case CELL_VOICE: return &c->active[2];
	case CELL_UIM: return &c->active[3];
	case CELL_IMSA: return &c->active[4];
	default: return NULL;
	}
}

static enum cell_result subscribed(unsigned source, const QcomQmiMessage *m, int enable)
{
	uint32_t n;
	const uint8_t *p = qcom_qmi_tlv(m, 2, &n);
	if (!p || n != 4 || get16(p) > 1 || !!get16(p) != !!get16(p + 2))
		return CELL_MALFORMED;
	if (get16(p))
		return CELL_REFUSED;
	if (source == CELL_UIM) {
		p = qcom_qmi_tlv(m, 0x10, &n);
		if (!p || n != 4)
			return CELL_MALFORMED;
		if ((p[0] & 1) != enable)
			return CELL_REFUSED;
	}
	return enable ? CELL_VALID : CELL_OFFLINE;
}

static void finish(struct cell_control *c, unsigned source, enum cell_control_event result,
		   const QcomQmiMessage *m)
{
	struct cell_action *a = cell_action_for(c, source);
	QcomQmiMessage expired = { .transaction = a->tid, .message = a->message };

	if (result != CELL_NOTICE) {
		int monitor = a->monitor;
		if (source < CELL_SOURCES && result == CELL_LOST)
			c->events[source] = CELL_OFFLINE;
		else if (source < CELL_SOURCES && monitor)
			c->events[source] = result == CELL_REPLY && m ? subscribed(source, m, a->enable) :
				result == CELL_BAD_REPLY ? CELL_MALFORMED : CELL_EXPIRED;
		clear_bytes((uint8_t *)a, sizeof(*a));
		if (source == CELL_NAS && !monitor && result != CELL_REPLY) {
			c->signal = (struct cell_signal){ 0 };
			c->signal_state = result == CELL_LOST ? CELL_OFFLINE :
				result == CELL_BAD_REPLY ? CELL_MALFORMED : CELL_EXPIRED;
		}
	}
	if (c->notify)
		c->notify(c->context, (enum cell_source)source, result, m ? m : &expired);
}

void cell_control_lost(struct cell_link *link, unsigned source)
{
	struct cell_action *a = cell_action_for(link->control, source);
	if (!a || ((source == CELL_IMSA || source == CELL_UIM) && !a->tid &&
		   link->control->events[source] == CELL_OFFLINE))
		return;
	if (a->tid)
		finish(link->control, source, a->sent ? CELL_UNCERTAIN : CELL_UNSENT, NULL);
	finish(link->control, source, CELL_LOST, NULL);
}

int cell_control_attach(struct cell_link *link, struct cell_control *c)
{
	if (!link || !c || !link->router.send || link->control)
		return -1;
	*c = (struct cell_control){ .notify = c->notify, .context = c->context, .can_send = c->can_send };
	link->control = c;
	return 0;
}

uint16_t cell_control_next(struct cell_link *link, enum cell_source source)
{
	struct cell_action *a = cell_action_for(link ? link->control : NULL, source);

	if (!a || a->tid || (unsigned)source >= link->ports || !link->remote[source])
		return 0;
	do {
		link->serial++;
	} while (!link->serial || link->serial == link->waiting[source] ||
		 (source == CELL_IMSA && link->serial == link->waiting[CELL_IMS_REG]));
	a->reserved = link->serial;
	return a->reserved;
}

/* libqmi 1cad4859, qmi-service-{nas,wms,voice}.json. This owner does not
 * export a generic modem command or change WMS storage or routing. */
static int allowed(unsigned source, uint16_t message, size_t bytes)
{
	if (source == CELL_NAS)
		return (message == 0x004f && !bytes) || (message == 3 && bytes == 8);
	if (source == CELL_UIM)
		return message == 0x2e && bytes == 7;
	if (source == CELL_IMSA)
		return message == 0x22 && bytes == 8;
	if (source == CELL_WMS && message == 0x22)
		return bytes == 12 || bytes == 16;
	if (source == CELL_WMS)
		return bytes && (message == 1 || message == 0x20 || message == 0x37 || message == 0x47);
	if (source == CELL_VOICE && message == 0x2f)
		return !bytes;
	return source == CELL_VOICE && bytes &&
	       (message == 3 || message == 0x20 || message == 0x21 || message == 0x22);
}

int cell_control_submit(struct cell_link *link, enum cell_source source, uint16_t tid,
			uint16_t message, const uint8_t *body, size_t bytes)
{
	struct cell_action *a = cell_action_for(link ? link->control : NULL, source);
	uint8_t data[QCOM_QMI_HEADER + CELL_ACTION_BODY];

	if (!a || a->tid || !tid || tid != a->reserved || tid != link->serial || (unsigned)source >= link->ports ||
	    !link->remote[source] || link->waiting[source] == tid || bytes > CELL_ACTION_BODY ||
	    (bytes && !body) || !allowed(source, message, bytes))
		return -1;
	/* A Raw Read is bound to a newly indicated, explicitly accepted
	 * storage location by the service. No generic read-through client. */
	if (source == CELL_WMS && message == 0x22 &&
	    (!link->control->can_send || link->control->can_send(link->control->context, source, tid, message) != 1))
		return -1;
	a->reserved = 0;
	data[0] = QCOM_QMI_REQUEST;
	data[1] = (uint8_t)tid;
	data[2] = (uint8_t)(tid >> 8);
	data[3] = (uint8_t)message;
	data[4] = (uint8_t)(message >> 8);
	data[5] = (uint8_t)bytes;
	data[6] = (uint8_t)(bytes >> 8);
	if (bytes)
		__builtin_memcpy(data + QCOM_QMI_HEADER, body, bytes);
	a->tid = tid;
	a->message = message;
	int rc = qcom_qrtr_send_data(&link->router, link->first_port + source, link->router.remote_node,
				     link->remote[source], data, QCOM_QMI_HEADER + bytes);
	clear_bytes(data, QCOM_QMI_HEADER + bytes);
	if (rc) {
		clear_bytes((uint8_t *)a, sizeof(*a));
		return -1;
	}
	a->sent = !a->queued;
	return 0;
}

/* libqmi 1cad4859 data/qmi-service-{uim:745-763,nas:395-451,
 * imsa:129-151}. All subscriptions use the same dedicated QRTR ports
 * as their corresponding queries. Never register a global routing rule. */
uint16_t cell_events_request(struct cell_link *l, enum cell_source source, int enable)
{
	if ((source != CELL_UIM && source != CELL_NAS && source != CELL_IMSA) ||
	    (enable != 0 && enable != 1))
		return 0;
	uint16_t tid = cell_control_next(l, source);
	if (!tid)
		return 0;
	uint8_t value = (uint8_t)enable;
	uint8_t body[] = { 0x10,1,0,value, 0x11,1,0,value };
	uint16_t message = 0x22;
	size_t bytes = sizeof body;
	if (source == CELL_NAS) {
		message = 3;
		body[0] = 0x13;
		body[4] = 0x19;
	} else if (source == CELL_UIM) {
		message = 0x2e;
		body[0] = 1;
		body[1] = 4;
		body[4] = body[5] = 0;
		bytes = 7;
	}
	if (cell_control_submit(l, source, tid, message, body, bytes)) {
		l->control->events[source] = CELL_QUEUE_FULL;
		return 0;
	}
	struct cell_action *a = cell_action_for(l->control, source);
	a->monitor = 1;
	a->enable = value;
	l->control->events[source] = CELL_PENDING;
	return tid;
}

uint16_t cell_signal_request(struct cell_link *link)
{
	uint16_t tx = cell_control_next(link, CELL_NAS);

	if (!tx || cell_control_submit(link, CELL_NAS, tx, 0x4f, NULL, 0))
		return 0;
	link->control->signal_state = CELL_PENDING;
	return tx;
}

void cell_control_expire(struct cell_link *link, enum cell_source source, uint16_t tid)
{
	struct cell_action *a = cell_action_for(link ? link->control : NULL, source);
	if (a && tid && a->tid == tid)
		finish(link->control, source, a->sent ? CELL_UNCERTAIN : CELL_UNSENT, NULL);
}

/* libqmi 1cad4859 data/qmi-service-nas.json:3813,4211. Retain raw signed
 * measurements from the same report. Do not infer 5G from a neighbouring cell. */
static enum cell_result signal_info(struct cell_signal *out, const QcomQmiMessage *m)
{
	struct cell_signal s = { 0 };
	uint32_t n;
	const uint8_t *v;

	*out = s;
	if (m->type == QCOM_QMI_RESPONSE) {
		v = qcom_qmi_tlv(m, 2, &n);
		if (!v || n != 4)
			return CELL_MALFORMED;
		if (get16(v) || get16(v + 2))
			return CELL_REFUSED;
	}
	v = qcom_qmi_tlv(m, 0x14, &n);
	if (v) {
		if (n != 6)
			return CELL_MALFORMED;
		s.lte_rssi = (int8_t)v[0];
		s.lte_rsrq = (int8_t)v[1];
		s.lte_rsrp = (int16_t)get16(v + 2);
		s.lte_snr = (int16_t)get16(v + 4);
		s.lte = s.lte_rsrp < 0 && s.lte_rsrp != INT16_MIN;
	}
	v = qcom_qmi_tlv(m, 0x17, &n);
	if (v) {
		if (n != 4)
			return CELL_MALFORMED;
		s.nr_rsrp = (int16_t)get16(v);
		s.nr_snr = (int16_t)get16(v + 2);
		s.nr = s.nr_rsrp < 0 && s.nr_rsrp != INT16_MIN;
	}
	v = qcom_qmi_tlv(m, 0x18, &n);
	if (v) {
		if (n != 2)
			return CELL_MALFORMED;
		s.nr_quality = (int16_t)get16(v);
		s.nr_rsrq = s.nr && s.nr_quality != INT16_MIN;
	}
	*out = s;
	return s.nr || s.lte ? CELL_VALID : CELL_STALE;
}

void cell_control_receive(struct cell_link *link, unsigned source, const QcomQmiMessage *m, int complete)
{
	struct cell_control *c = link->control;
	struct cell_action *a = cell_action_for(c, source);
	int reply = m->type == QCOM_QMI_RESPONSE;

	if (!a)
		return;
	/* A changed call list can recycle the targeted ID before a GLINK intent
	 * becomes available. Cancel only commands that have not left this host. */
	if (source == CELL_VOICE && m->type == QCOM_QMI_INDICATION && m->message == 0x2e) {
		if (!complete) {
			cell_control_lost(link, source);
			return;
		}
		if (a->queued && a->message >= 0x20 && a->message <= 0x22)
			finish(c, source, CELL_UNSENT, NULL);
	}
	if (reply) {
		if (!a->sent || m->transaction != a->tid || m->message != a->message)
			return;
		if (!complete) {
			finish(c, source, CELL_BAD_REPLY, NULL);
			return;
		}
	} else if (m->type != QCOM_QMI_INDICATION || !complete ||
		   !((source == CELL_NAS && m->message == 0x51) ||
		     (source == CELL_WMS && (m->message == 1 || m->message == 0x4b)) ||
		     (source == CELL_VOICE && m->message == 0x2e))) {
		return;
	}
	if (source == CELL_NAS && (!reply || !a->monitor)) {
		c->signal_state = signal_info(&c->signal, m);
		if (!reply && a->tid && !a->monitor)
			clear_bytes((uint8_t *)a, sizeof(*a));
	}
	finish(c, source, reply ? CELL_REPLY : CELL_NOTICE, m);
}

int cell_control_enqueue(struct cell_link *link, unsigned source, const uint8_t *frame, uint32_t n)
{
	struct cell_action *a = cell_action_for(link->control, source);
	if (!a || !a->tid || n < QCOM_QRTR_HEADER + QCOM_QMI_HEADER)
		return 0;
	const uint8_t *m = frame + QCOM_QRTR_HEADER;
	if (a->tid != get16(m + 1))
		return 0;
	uint32_t bytes = QCOM_QMI_HEADER + get16(m + 5);
	if (a->sent || a->queued || get16(m + 3) != a->message || n > sizeof(a->frame) ||
	    n != QCOM_QRTR_HEADER + ((bytes + 3u) & ~3u))
		return -1;
	__builtin_memcpy(a->frame, frame, n);
	a->queued = (uint16_t)n;
	return 1;
}

void cell_control_sent(struct cell_action *a)
{
	clear_bytes(a->frame, a->queued);
	a->queued = 0;
	a->sent = 1;
}
