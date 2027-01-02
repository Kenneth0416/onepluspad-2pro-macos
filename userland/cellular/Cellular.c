/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Cellular.h"

/* libqmi 1cad4859 qmi-enums.h:106–138 and the five service definitions
 * listed in README.md. Only status queries with no request TLVs. */
static const struct {
	uint8_t service, request, indication;
} messages[] = {
	[CELL_UIM] = { 0x0b, 0x2f, 0x32 },
	[CELL_NAS] = { 0x03, 0x24, 0x24 },
	[CELL_WDS] = { 0x01, 0x22, 0x22 },
	[CELL_WMS] = { 0x05, 0x4a, 0x4b },
	[CELL_IMSA] = { 0x21, 0x21, 0x24 },
};

static uint16_t le16(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

/* The generic parser permits packet padding. Inside the QRTR data length
 * the QMI message and each singleton TLV must instead be unambiguous. */
static int complete(const QcomQmiMessage *m, uint32_t length)
{
	uint32_t seen[8] = { 0 }; /* 256 possible one-byte TLV types. */

	if (m->length + QCOM_QMI_HEADER != length)
		return 0;
	for (uint32_t i = 0; i < m->length;) {
		uint8_t type = m->tlvs[i];
		uint32_t bit = 1u << (type % 32);

		if (m->length - i < 3 || seen[type / 32] & bit)
			return 0;
		seen[type / 32] |= bit;
		i += 3u + le16(m->tlvs + i + 1);
		if (i > m->length)
			return 0;
	}
	return 1;
}

/* qmi-service-uim.json:21–94. Skip all but card state, application kind
 * and readiness. GW Primary is slot:application (ModemManager helpers:2956). */
static int card(const uint8_t *v, uint32_t n, struct cell_status *s)
{
	enum cell_sim sim = SIM_UNKNOWN;
	int empty = 1;

	if (n < 9)
		return 0;
	unsigned app = v[0], slot = v[1], cards = v[8];
	v += 9;
	n -= 9;
	for (unsigned i = 0; i < cards; i++) {
		if (n < 6)
			return 0;
		unsigned state = v[0], apps = v[5];

		empty &= state == 0;
		if (i == slot)
			sim = state == 0 ? SIM_ABSENT : state == 1 ? SIM_NOT_READY :
			      state == 2 ? SIM_ERROR : SIM_UNKNOWN;
		v += 6;
		n -= 6;
		for (unsigned j = 0; j < apps; j++) {
			if (n < 14 || 14u + v[6] > n)
				return 0;
			unsigned size = 14u + v[6];

			if (i == slot && j == app && state == 1 &&
			    (v[0] == 1 || v[0] == 2) && v[1] == 7)
				sim = SIM_READY;
			v += size;
			n -= size;
		}
	}
	if (n || (slot != UINT8_MAX && slot >= cards))
		return 0;
	s->sim = empty ? SIM_ABSENT : sim;
	return 1;
}

/* qmi-service-nas.json:756–803,955–966,979–1025,1208–1219. */
static int serving(const QcomQmiMessage *m, const uint8_t *v, uint32_t n, struct cell_status *s)
{
	struct cell_serving now = { .registration = REG_UNKNOWN };
	const uint8_t *plmn, *pcs;

	if (n < 5 || n != 5u + v[4])
		return 0;
	if (v[0] <= REG_UNKNOWN)
		now.registration = (enum cell_registration)v[0];
	if (v[2] <= PS_DETACHED)
		now.packet = (enum cell_attach)v[2];
	for (unsigned i = 5; i < n; i++)
		if (v[i] && v[i] < 32)
			now.radios |= 1u << v[i];
	plmn = qcom_qmi_tlv(m, 0x12, &n);
	if (plmn && now.registration == REG_REGISTERED) {
		if (n < 5 || n != 5u + plmn[4] || le16(plmn) > 999 || le16(plmn + 2) > 999)
			return 0;
		now.has_plmn = 1;
		now.mcc = le16(plmn);
		now.mnc = le16(plmn + 2);
		now.name_length = plmn[4];
		for (unsigned i = 0; i < now.name_length; i++)
			now.name[i] = plmn[5 + i];
		pcs = qcom_qmi_tlv(m, m->type == QCOM_QMI_RESPONSE ? 0x27 : 0x29, &n);
		if (now.mnc > 99)
			now.mnc_digits = 3;
		else if (pcs && n == 5 && le16(pcs) == now.mcc && le16(pcs + 2) == now.mnc && pcs[4] <= 1)
			now.mnc_digits = pcs[4] ? 3 : 2;
	}
	s->serving = now;
	return 1;
}

/* qmi-service-imsa.json:55–95,182–216. A missing report is unknown.
 * Never infer VoLTE or VoNR from the WWAN transport. */
static int ims_services(const QcomQmiMessage *m, struct cell_status *s)
{
	static const uint8_t tags[] = { 0x10, 0x11, 0x13, 0x14 };
	unsigned report[4] = { 0 };

	for (unsigned i = 0; i < 4; i++) {
		uint32_t n;
		const uint8_t *v = qcom_qmi_tlv(m, tags[i], &n);

		if (!v)
			continue;
		if (n != 4)
			return 0;
		if (v[0] <= 2 && !v[1] && !v[2] && !v[3])
			report[i] = 1u + v[0];
	}
	s->ims = (struct cell_ims){ report[0], report[1], report[2], report[3] };
	return 1;
}

static void clear_source(struct cell_link *link, unsigned i, enum cell_result result)
{
	struct cell_status *s = &link->status;

	/* Block traffic during a refresh. Any failed or lost source ends the binding. */
	if ((i == CELL_UIM || i == CELL_NAS || i == CELL_WDS) && result != CELL_PENDING)
		link->map.exclusive = 0;
	link->waiting[i] = 0;
	s->source[i] = result;
	if (i == CELL_UIM)
		s->sim = SIM_UNKNOWN;
	else if (i == CELL_NAS)
		s->serving = (struct cell_serving){ .registration = REG_UNKNOWN };
	else if (i == CELL_WDS) {
		s->bearer = PDN_UNKNOWN;
		s->reconfigure = 0;
	} else if (i == CELL_WMS)
		s->sms_transport = SMS_UNKNOWN;
	else
		s->ims = (struct cell_ims){ 0 };
}

/* A new primary SIM or a lost registration must not inherit a previous
 * connection. The owner can request a fresh snapshot after a transition. */
static void invalidate(struct cell_link *link, unsigned source)
{
	for (unsigned i = CELL_NAS; i < CELL_SOURCES; i++) {
		if (source != CELL_UIM && !(source == CELL_NAS && i == CELL_WDS))
			continue;
		if (link->status.source[i] == CELL_VALID || link->waiting[i])
			clear_source(link, i, CELL_STALE);
	}
}

static void receive(void *context, QcomQrtr *router, uint32_t port, uint32_t node,
		    uint32_t from, const uint8_t *data, uint32_t length)
{
	struct cell_link *link = context;
	unsigned i = port - link->first_port;
	struct cell_status *s = &link->status;
	QcomQmiMessage m;
	const uint8_t *v;
	uint32_t n;
	int valid = 0;

	if (i >= CELL_SOURCES || !from || from != link->remote[i] || node != router->remote_node ||
	    qcom_qmi_parse(data, length, &m))
		return;
	int reply = m.type == QCOM_QMI_RESPONSE;
	if (reply) {
		if (!link->waiting[i] || m.transaction != link->waiting[i] || m.message != messages[i].request)
			return;
	} else if (m.type != QCOM_QMI_INDICATION || m.message != messages[i].indication) {
		return;
	}
	if (!complete(&m, length))
		goto invalid;
	if (reply) {
		v = qcom_qmi_tlv(&m, 2, &n);
		if (!v || n != 4)
			goto invalid;
		if (le16(v) || le16(v + 2)) {
			invalidate(link, i);
			clear_source(link, i, CELL_REFUSED);
			return;
		}
	}
	/* WMS uses distinct tags in reply and indication (qmi-service-wms.json:772–798). */
	v = qcom_qmi_tlv(&m, i == CELL_UIM || (i == CELL_WMS && reply) ? 0x10 : 1, &n);
	if (i == CELL_IMSA)
		valid = ims_services(&m, s);
	else if (!v)
		goto invalid;
	else if (i == CELL_UIM)
		valid = card(v, n, s);
	else if (i == CELL_NAS)
		valid = serving(&m, v, n, s);
	else if (i == CELL_WMS && n == 1) {
		s->sms_transport = v[0] <= 4 ? (enum cell_sms_transport)(v[0] + 1) : SMS_UNKNOWN;
		valid = 1;
	} else if (i == CELL_WDS && n == (reply ? 1u : 2u) && (reply || v[1] <= 1)) {
		s->bearer = v[0] <= PDN_STARTING ? (enum cell_packet)v[0] : PDN_UNKNOWN;
		s->reconfigure = !reply && v[1];
		if (s->bearer != PDN_UP || s->reconfigure)
			link->map.exclusive = 0;
		valid = 1;
	}
	if (valid) {
		if ((i == CELL_UIM && (s->sim != SIM_READY || !reply)) ||
		    (i == CELL_NAS && (s->serving.registration != REG_REGISTERED || s->serving.packet != PS_ATTACHED)))
			invalidate(link, i);
		/* An indication supersedes the unanswered snapshot. */
		link->waiting[i] = 0;
		s->source[i] = CELL_VALID;
		return;
	}
invalid:
	invalidate(link, i);
	clear_source(link, i, CELL_MALFORMED);
}

int cell_refresh(struct cell_link *link, enum cell_source i)
{
	if (!link || (unsigned)i >= CELL_SOURCES || !link->remote[i] || link->waiting[i])
		return -1;
	clear_source(link, i, CELL_PENDING);
	if (!++link->serial)
		link->serial++;
	link->waiting[i] = link->serial;
	uint8_t get[QCOM_QMI_HEADER] = { QCOM_QMI_REQUEST, (uint8_t)link->serial,
		(uint8_t)(link->serial >> 8), messages[i].request, 0, 0, 0 };
	if (qcom_qrtr_send_data(&link->router, link->first_port + i, link->router.remote_node,
				link->remote[i], get, sizeof get)) {
		invalidate(link, i);
		clear_source(link, i, CELL_QUEUE_FULL);
		return -1;
	}
	return 0;
}

void cell_expire(struct cell_link *link, enum cell_source i, uint16_t transaction)
{
	if (link && (unsigned)i < CELL_SOURCES && transaction && link->waiting[i] == transaction) {
		invalidate(link, i);
		clear_source(link, i, CELL_EXPIRED);
	}
}

int cell_start(struct cell_link *link, QcomQrtrSend queue, void *context,
	       uint32_t node, uint32_t first_port, const uint32_t instances[CELL_SOURCES])
{
	if (!link || !queue || !instances || node == QCOM_QRTR_NODE_BROADCAST ||
	    !first_port || first_port > QCOM_QRTR_PORT_CTRL - CELL_SOURCES)
		return -1;
	*link = (struct cell_link){ 0 };
	qcom_qrtr_init(&link->router, node, queue, context);
	link->first_port = first_port;
	for (unsigned i = 0; i < CELL_SOURCES; i++) {
		link->instances[i] = instances[i];
		clear_source(link, i, CELL_OFFLINE);
		if (qcom_qrtr_add_client(&link->router, first_port + i, receive, link))
			return -1;
	}
	qcom_qrtr_start(&link->router);
	if (!link->router.hello_sent) {
		cell_stop(link);
		return -1;
	}
	return 0;
}

int cell_receive(struct cell_link *link, const uint8_t *frame, uint32_t length)
{
	if (!link || !link->router.send || !frame)
		return -1;
	QcomQrtr *q = &link->router;

	if (qcom_qrtr_receive(q, frame, length))
		return -1;
	/* A dedicated router only needs its five services. Unrelated announcements
	 * must not fill QCOM_QRTR_MAX_REMOTE before those servers appear. */
	uint32_t ports[CELL_SOURCES] = { 0 };
	unsigned kept = 0;
	for (unsigned j = 0; j < q->remote_count; j++) {
		if ((q->hello_received && q->remote[j].node != q->remote_node) ||
		    !q->remote[j].port || q->remote[j].port >= QCOM_QRTR_PORT_CTRL)
			continue;
		for (unsigned i = 0; i < CELL_SOURCES; i++) {
			if (q->remote[j].service != messages[i].service || q->remote[j].instance != link->instances[i])
				continue;
			ports[i] = ports[i] ? QCOM_QRTR_PORT_CTRL : q->remote[j].port;
			q->remote[kept++] = q->remote[j];
			break;
		}
	}
	q->remote_count = kept;
	for (unsigned i = 0; i < CELL_SOURCES; i++) {
		uint32_t server = q->hello_received && ports[i] != QCOM_QRTR_PORT_CTRL ? ports[i] : 0;

		if (link->remote[i] == server)
			continue;
		if (link->remote[i])
			invalidate(link, i);
		clear_source(link, i, CELL_OFFLINE);
		link->remote[i] = server;
		if (server)
			cell_refresh(link, i);
	}
	if (!q->hello_received)
		q->resume_owed = 0;
	return q->resume_owed ? 1 : 0;
}

int cell_flush(struct cell_link *link)
{
	if (!link || !link->router.send)
		return -1;
	return qcom_qrtr_poll(&link->router) < 0 ? 1 : 0;
}

void cell_stop(struct cell_link *link)
{
	if (link)
		*link = (struct cell_link){ 0 };
}

enum cell_data cell_bearer_state(const struct cell_status *s)
{
	if (!s || s->source[CELL_UIM] != CELL_VALID || s->sim == SIM_UNKNOWN)
		return CELL_DATA_UNKNOWN;
	if (s->sim != SIM_READY)
		return s->sim == SIM_ABSENT ? CELL_NO_SIM : CELL_SIM_UNREADY;
	if (s->source[CELL_NAS] != CELL_VALID || s->serving.registration == REG_UNKNOWN)
		return CELL_DATA_UNKNOWN;
	if (s->serving.registration != REG_REGISTERED)
		return CELL_NO_REGISTRATION;
	if (s->serving.packet == PS_UNKNOWN)
		return CELL_DATA_UNKNOWN;
	if (s->serving.packet != PS_ATTACHED)
		return CELL_NOT_ATTACHED;
	if (s->source[CELL_WDS] != CELL_VALID || s->bearer == PDN_UNKNOWN)
		return CELL_DATA_UNKNOWN;
	if (s->bearer != PDN_UP)
		return CELL_NO_BEARER;
	if (s->reconfigure)
		return CELL_RECONFIGURE;
	return CELL_BEARER_READY;
}

enum cell_data cell_data_state(const struct cell_status *s, const struct cell_network *network)
{
	enum cell_data state = cell_bearer_state(s);

	if (state != CELL_BEARER_READY)
		return state;
	if (!network)
		return CELL_DATA_UNKNOWN;
	if (!network->enabled)
		return CELL_NO_SERVICE;
	return network->ipv4 || network->ipv6 ? CELL_CONFIGURED : CELL_NO_IP;
}
