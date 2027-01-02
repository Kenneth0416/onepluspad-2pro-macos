/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularWda.h"

/* libqmi 1cad4859 data/qmi-service-wda.json:175-267. Only Get Data
 * Format, with Endpoint Info. It has no endpoint echo in the response. */
enum { GET_FORMAT = 0x21, QUERY_BYTES = QCOM_QMI_HEADER + 11 };

static uint32_t le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void request(const struct cell_wda *w, uint8_t *out)
{
	uint32_t i = w->endpoint.interface_number;
	const uint8_t qmi[QUERY_BYTES] = {
		QCOM_QMI_REQUEST, w->transaction, w->transaction >> 8, GET_FORMAT, 0, 11, 0,
		0x10, 8, 0, w->endpoint.type, 0, 0, 0, i, i >> 8, i >> 16, i >> 24
	};

	__builtin_memcpy(out, qmi, sizeof qmi);
}

/* qmi-enums-wda.h:51-54,75-84. QMAP v2-v5 are distinct wire formats.
 * Linux v6.18 rmnet.rst:30-54 only covers our plain four-byte MAP header. */
static enum cell_wda_state parse(struct cell_wda *w, const QcomQmiMessage *m)
{
	uint32_t value[0x1c] = { 0 }, seen = 0;

	for (uint32_t pos = 0; pos < m->length;) {
		const uint8_t *v = m->tlvs + pos;
		unsigned tag = v[0];

		if (m->length - pos < 3)
			return CELL_WDA_MALFORMED;
		unsigned bytes = v[1] | v[2] << 8;

		if (bytes > m->length - pos - 3)
			return CELL_WDA_MALFORMED;
		if (tag != 2 && (tag < 0x10 || tag > 0x1b || tag == 0x19))
			return CELL_WDA_UNSUPPORTED;
		if ((seen & (1u << tag)) || bytes != (tag == 0x10 || tag == 0x1b ? 1u : 4u))
			return CELL_WDA_MALFORMED;
		seen |= 1u << tag;
		value[tag] = bytes == 1 ? v[3] : le32(v + 3);
		pos += 3 + bytes;
	}
	if (!(seen & (1u << 2)))
		return CELL_WDA_MALFORMED;
	if (value[2])
		return CELL_WDA_REFUSED;
	/* Require explicit QoS, padding and flow-control answers. A missing
	 * upper bound never implies an unlimited or single-packet transfer. */
	if (!(seen & (1u << 0x10)) || value[0x10] || value[0x11] != 2 ||
	    value[0x12] != 5 || value[0x13] != 5 || value[0x14] ||
	    !value[0x15] || !value[0x16] || !value[0x17] || !value[0x18] ||
	    !(seen & (1u << 0x1a)) || value[0x1a] || !(seen & (1u << 0x1b)) || value[0x1b])
		return CELL_WDA_UNSUPPORTED;
	uint32_t minimum = w->link->settings.mtu + 4u;

	if (value[0x16] < minimum || value[0x18] < minimum)
		return CELL_WDA_UNSUPPORTED;
	w->rx_packets = value[0x15];
	w->rx_bytes = value[0x16];
	w->tx_packets = value[0x17];
	w->tx_bytes = value[0x18];
	return CELL_WDA_PLAIN;
}

static void reset(struct cell_wda *w, enum cell_wda_state state)
{
	int bound = w->bound;

	w->bound = 0;
	w->state = state;
	w->query.length = 0;
	w->transaction = 0;
	w->rx_bytes = w->rx_packets = w->tx_bytes = w->tx_packets = 0;
	if (bound)
		cell_map_unbind(w->link, w->generation);
}

static void drop_ack(struct cell_wda *w)
{
	QcomQrtr *q = &w->link->router;

	w->resume.length = 0;
	if (q->resume_owed && q->resume_from == w->port)
		q->resume_owed = 0;
}

void cell_wda_sync(struct cell_wda *w)
{
	if (!w || !w->link)
		return;
	const struct cell_link *link = w->link;
	const QcomQrtr *q = &link->router;
	uint32_t server = 0;

	for (unsigned i = 0; q->hello_received && i < q->remote_count; i++) {
		if (q->remote[i].node != q->remote_node || q->remote[i].service != CELL_WDA_SERVICE ||
		    q->remote[i].instance != w->instance || !q->remote[i].port ||
		    q->remote[i].port >= QCOM_QRTR_PORT_CTRL)
			continue;
		if (server) {
			server = 0; /* ambiguous service */
			break;
		}
		server = q->remote[i].port;
	}
	if (w->server != server || w->node != q->remote_node) {
		drop_ack(w);
		reset(w, w->generation ? CELL_WDA_STALE : CELL_WDA_IDLE);
		w->server = server;
		w->node = q->remote_node;
	}
	if (w->generation && (w->generation != link->map.generation ||
	    link->status.source[CELL_WDS_SETTINGS] != CELL_VALID ||
	    (w->bound && !link->map.exclusive)))
		reset(w, CELL_WDA_STALE);
}

static void receive(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t server,
		    const uint8_t *data, uint32_t length)
{
	struct cell_wda *w = context;
	QcomQmiMessage m;

	cell_wda_sync(w);
	if (!w->link || q != &w->link->router || port != w->port || !server ||
	    node != w->node || server != w->server || !w->transaction || w->query.length ||
	    qcom_qmi_parse(data, length, &m) || m.type != QCOM_QMI_RESPONSE ||
	    m.message != GET_FORMAT || m.transaction != w->transaction)
		return;
	w->transaction = 0;
	w->state = m.length + QCOM_QMI_HEADER == length ? parse(w, &m) : CELL_WDA_MALFORMED;
}

int cell_wda_open(struct cell_wda *w, struct cell_link *link, uint32_t port, uint32_t instance)
{
	if (!w || w->link || !link || link->wda || !link->router.send || !port || port >= QCOM_QRTR_PORT_CTRL ||
	    port - link->first_port < CELL_VOICE_PORTS)
		return -1;
	QcomQrtr *q = &link->router;

	for (unsigned i = 0; i < q->local_count; i++)
		if (q->local[i].port == port || q->local[i].receive == receive)
			return -1;
	if (qcom_qrtr_add_client(q, port, receive, w))
		return -1;
	*w = (struct cell_wda){ .link = link, .port = port, .instance = instance, .sequence = w->sequence };
	link->wda = w;
	cell_wda_sync(w);
	return 0;
}

void cell_wda_close(struct cell_wda *w)
{
	if (!w || !w->link)
		return;
	drop_ack(w);
	reset(w, CELL_WDA_STALE);
	(void)qcom_qrtr_remove_port(&w->link->router, w->port);
	w->link->wda = NULL;
	*w = (struct cell_wda){ .port = w->port, .instance = w->instance, .sequence = w->sequence };
}

int cell_wda_query(struct cell_wda *w, uint64_t generation, struct cell_wda_endpoint ep)
{
	cell_wda_sync(w);
	/* qmi-enums.h:195-202. Type zero and 0xff are not hardware. */
	if (!w || !w->link || !w->server || w->transaction || w->sequence == UINT16_MAX ||
	    !ep.type || ep.type > 6 || ep.interface_number == UINT32_MAX ||
	    w->link->map.exclusive || !cell_wds_current(w->link, generation))
		return -1;
	reset(w, CELL_WDA_PENDING);
	w->generation = generation;
	w->endpoint = ep;
	w->transaction = ++w->sequence;
	uint8_t qmi[QUERY_BYTES];

	request(w, qmi);
	if (!qcom_qrtr_send_data(&w->link->router, w->port, w->node, w->server, qmi, sizeof qmi))
		return 0;
	reset(w, CELL_WDA_QUEUE_FULL);
	return -1;
}

void cell_wda_timeout(struct cell_wda *w, uint16_t transaction)
{
	if (w && transaction && transaction == w->transaction)
		reset(w, CELL_WDA_EXPIRED);
}

int cell_wda_bind_map(struct cell_wda *w, struct cell_wda_endpoint ep, const struct cell_map_route *r)
{
	cell_wda_sync(w);
	if (!w || !r || w->state != CELL_WDA_PLAIN || w->bound || ep.type != w->endpoint.type ||
	    ep.interface_number != w->endpoint.interface_number || r->generation != w->generation ||
	    !cell_wds_current(w->link, w->generation) || r->rx.bytes < w->rx_bytes ||
	    r->rx.packets < w->rx_packets || r->format != CELL_MAP_PLAIN_V1)
		return -1;
	struct cell_map_route route = *r;

	/* RX must accommodate the entire negotiated aggregate. TX can use a
	 * smaller provider-owned window. Padding and MUX are not inferred. */
	route.rx.bytes = w->rx_bytes;
	route.rx.packets = w->rx_packets;
	if (route.tx.bytes > w->tx_bytes)
		route.tx.bytes = w->tx_bytes;
	if (route.tx.packets > w->tx_packets)
		route.tx.packets = w->tx_packets;
	if (cell_map_bind(w->link, &route))
		return -1;
	w->bound = 1;
	return 0;
}

int cell_wda_enqueue(struct cell_wda *w, const uint8_t *frame, uint32_t length)
{
	if (!w || !w->link || !frame || length < QCOM_QRTR_HEADER || le32(frame + 12) != w->port)
		return 0;
	uint32_t type = le32(frame + 4);
	struct cell_mpss_frame *slot;

	if (length != QCOM_QRTR_HEADER + 20u || length > sizeof w->query.bytes ||
	    le32(frame) != 1 || le32(frame + 8) != w->link->router.local_node)
		return -1;
	if (!w->server || le32(frame + 24) != w->node || le32(frame + 28) != w->server)
		return type == QCOM_QRTR_RESUME_TX ? 1 : -1;
	if (type == QCOM_QRTR_RESUME_TX && le32(frame + 20) == 20) {
		slot = &w->resume;
	} else if (type == QCOM_QRTR_DATA && w->transaction && le32(frame + 20) == QUERY_BYTES) {
		uint8_t expected[QUERY_BYTES];

		request(w, expected);
		if (w->query.length || __builtin_memcmp(expected, frame + QCOM_QRTR_HEADER, sizeof expected))
			return -1;
		slot = &w->query;
	} else {
		return -1;
	}
	__builtin_memcpy(slot->bytes, frame, length);
	slot->length = length;
	return 1;
}

enum cell_mpss_state cell_wda_drain(struct cell_wda *w, struct cell_mpss *m)
{
	if (!w || !w->link)
		return CELL_MPSS_READY;
	if (!m || w->link != &m->link || !m->channel || !m->edge)
		return CELL_MPSS_ERROR;
	cell_wda_sync(w);
	for (unsigned pass = 0; pass < 2; pass++) {
		struct cell_mpss_frame *slot = pass ? &w->query : &w->resume;

		if (!slot->length)
			continue;
		if (pass && !cell_wds_current(w->link, w->generation))
			return CELL_MPSS_BLOCKED;
		int rc = qcom_glink_send(m->edge, m->channel, slot->bytes, slot->length);

		if (rc == QcomGlinkAgain)
			return CELL_MPSS_BLOCKED;
		if (rc != QcomGlinkOk)
			return CELL_MPSS_ERROR;
		slot->length = 0;
	}
	return CELL_MPSS_READY;
}
