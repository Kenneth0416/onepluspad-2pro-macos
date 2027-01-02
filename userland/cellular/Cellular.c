/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Cellular.h"
#include "CellularControl.h"
#include "CellularWda.h"
#include "CellularWDSInternal.h"

/* libqmi 1cad4859 qmi-enums.h:106–138 and the service definitions
 * listed in README.md. Only Current Settings carries a filter TLV. */
static const struct {
	uint8_t service, request, indication;
} messages[] = {
	[CELL_UIM] = { 0x0b, 0x2f, 0x32 },
	[CELL_NAS] = { 0x03, 0x24, 0x24 },
	[CELL_WDS] = { 0x01, 0x22, 0x22 },
	[CELL_WMS] = { 0x05, 0x4a, 0x4b },
	[CELL_IMSA] = { 0x21, 0x21, 0x24 },
	[CELL_VOICE] = { 0x09, 0, 0x2e }, /* passive, never request party data */
	[CELL_IMS_REG] = { 0x21, 0x20, 0x23 },
	[CELL_WDS_SETTINGS] = { 0x01, 0x2d, 0 },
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
	if (v[1] <= PS_DETACHED)
		now.circuit = (enum cell_attach)v[1];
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

/* libqmi 1cad4859 qmi-service-imsa.json:21-95,153-216. Missing or
 * unrecognized values stay unknown, separately from service availability. */
static int ims_enum(const QcomQmiMessage *m, uint8_t tag, unsigned max, unsigned *value)
{
	uint32_t n;
	const uint8_t *v = qcom_qmi_tlv(m, tag, &n);

	*value = 0;
	if (!v)
		return 1;
	if (n != 4)
		return 0;
	if (v[0] <= max && !v[1] && !v[2] && !v[3])
		*value = 1u + v[0];
	return 1;
}

static int ims_services(const QcomQmiMessage *m, struct cell_status *s)
{
	static const uint8_t tags[] = { 0x10, 0x11, 0x13, 0x14 };
	unsigned report[4];

	for (unsigned i = 0; i < 4; i++)
		if (!ims_enum(m, tags[i], 2, report + i))
			return 0;
	s->ims = (struct cell_ims){ report[0], report[1], report[2], report[3] };
	return 1;
}

static int ims_registration(const QcomQmiMessage *m, struct cell_status *s)
{
	unsigned state, access;
	uint8_t tag = m->type == QCOM_QMI_RESPONSE ? 0x12 : 0x11;

	if (!ims_enum(m, tag, 3, &state) || !ims_enum(m, tag + 2, 2, &access))
		return 0;
	s->ims_registration = (struct cell_ims_registration){ state, access };
	return 1;
}

/* qmi-service-voice.json:180-228, qmi-enums-voice.h:62-133. Only TLV 1:
 * count followed by 7-byte records. IDs exist only for duplicate detection. */
static int call_status(const uint8_t *v, uint32_t n, struct cell_status *s)
{
	struct cell_calls now = { 0 };
	uint32_t seen[8] = { 0 };

	if (!n || n != 1 + 7u * v[0])
		return 0;
	for (unsigned i = 0; i < v[0]; i++) {
		const uint8_t *p = v + 1 + i * 7;
		unsigned id = p[0], state = p[1], type = p[2], mode = p[4];
		uint32_t bit = 1u << (id % 32);

		if (seen[id / 32] & bit)
			return 0;
		seen[id / 32] |= bit;
		if (type != 0 && type != 2)
			continue;
		if (state >= CALL_STATES)
			state = CALL_UNKNOWN;
		if (mode >= CALL_MODES)
			mode = CALL_MODE_UNKNOWN;
		now.count[state][type == 2 ? CALL_VOICE_IP : CALL_VOICE][mode]++;
		if (state != CALL_ENDED)
			now.current++;
	}
	s->calls = now;
	return 1;
}

/* libqmi 1cad4859 qmi-service-wds.json:79-91,1719-1924. IPv4 values
 * are little-endian integers. IPv6 is eight network-order words. */
static uint32_t le32(const uint8_t *v)
{
	return le16(v) | (uint32_t)le16(v + 2) << 16;
}

static int current_settings(const QcomQmiMessage *m, struct cell_link *link)
{
	static const uint8_t tags[][4] = { { 0x1e, 0x20, 0x15, 0x16 }, { 0x25, 0x26, 0x27, 0x28 } };
	struct cell_ip_settings ip = { .generation = link->map.generation };
	uint8_t *fields[] = { ip.address, ip.gateway, ip.dns[0], ip.dns[1] };
	uint32_t n;
	const uint8_t *v = qcom_qmi_tlv(m, 0x2b, &n);

	/* qmi-enums-wds.h:60-64. A WDS client reports one IP family. */
	if (!v || n != 1 || (*v != 4 && *v != 6))
		return 0;
	int v6 = *v == 6;

	ip.family = v6 ? CELL_MAP_IPV6 : CELL_MAP_IPV4;
	v = qcom_qmi_tlv(m, 0x29, &n);
	if (!v || n != 4)
		return 0;
	ip.mtu = le32(v);
	if (!cell_map_valid_mtu(ip.family, ip.mtu))
		return 0;
	v = qcom_qmi_tlv(m, 0x21, &n);
	if (v6 && v)
		return 0;
	if (!v6) {
		if (!v || n != 4)
			return 0;
		uint32_t mask = le32(v);

		/* RFC 4632 §3.1: no one bits after the first zero. */
		if (~mask & (~mask + 1u))
			return 0;
		for (; mask; mask <<= 1)
			ip.prefix++;
	}
	for (unsigned i = 0; i < 4; i++) {
		/* No cross-family merging, even with a common access technology. */
		if (qcom_qmi_tlv(m, tags[!v6][i], &n))
			return 0;
		v = qcom_qmi_tlv(m, tags[v6][i], &n);
		if (!v && i)
			continue;
		unsigned bytes = v6 ? 16 : 4;
		int prefix = v6 && i < 2;

		if (!v || n != bytes + prefix || (prefix && v[16] > 128))
			return 0;
		uint8_t *a = fields[i];
		unsigned nonzero = 0;

		for (unsigned j = 0; j < bytes; j++) {
			a[j] = v[v6 ? j : 3 - j];
			nonzero |= a[j];
		}
		if (!nonzero && i)
			continue;
		/* RFC 1122 §3.2.1.3 and RFC 4291 §2.5: never use an
		 * unspecified, loopback or multicast address as unicast. */
		if (!nonzero || (!v6 && (!a[0] || a[0] == 127 || a[0] >= 224)) ||
		    (v6 && (a[0] == 0xff || (a[15] == 1 && !__builtin_memcmp(a, (uint8_t[15]){ 0 }, 15)))))
			return 0;
		if (i == 0 && v6)
			ip.prefix = v[16];
		else if (i == 1) {
			ip.has_gateway = 1;
			ip.gateway_prefix = v6 ? v[16] : ip.prefix;
		} else if (i >= 2) {
			ip.dns_mask |= 1u << (i - 2);
		}
	}
	link->settings = ip;
	return 1;
}

static void clear_source(struct cell_link *link, unsigned i, enum cell_result result)
{
	struct cell_status *s = &link->status;

	if (i <= CELL_WDS && (result != CELL_PENDING || link->session.transaction || link->mux.transaction))
		wds_lost(link);
	/* Block traffic during a refresh. Any failed or lost source ends the binding. */
	if ((i == CELL_UIM || i == CELL_NAS || i == CELL_WDS) &&
	    (result != CELL_PENDING || link->waiting[CELL_WDS_SETTINGS]))
		cell_map_unbind(link, link->map.generation);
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
	else if (i == CELL_IMSA)
		s->ims = (struct cell_ims){ 0 };
	else if (i == CELL_IMS_REG)
		s->ims_registration = (struct cell_ims_registration){ 0 };
	else if (i == CELL_VOICE)
		s->calls = (struct cell_calls){ 0 };
	else if (i == CELL_WDS_SETTINGS)
		link->settings = (struct cell_ip_settings){ 0 };
}

/* A new primary SIM or a lost registration must not inherit a previous
 * connection. The owner can request a fresh snapshot after a transition. */
static void invalidate(struct cell_link *link, unsigned source)
{
	for (unsigned i = CELL_NAS; i < CELL_STATUS_COUNT; i++) {
		if (source != CELL_UIM && !(source == CELL_NAS && i == CELL_WDS))
			continue;
		if (source == CELL_UIM && link->control && i < link->ports)
			cell_control_lost(link, i);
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

	if (i >= link->ports || !from || from != link->remote[i] || node != router->remote_node ||
	    qcom_qmi_parse(data, length, &m))
		return;
	int reply = m.type == QCOM_QMI_RESPONSE;
	if (link->control)
		cell_control_receive(link, i, &m, complete(&m, length));
	if (i == CELL_WDS && reply && (m.message == CELL_WDS_BIND_MUX || m.message == CELL_WDS_SET_FAMILY)) {
		cell_mux_reply(link, &m, complete(&m, length));
		return;
	}
	if (i == CELL_WDS && reply && (m.message == CELL_WDS_START_DEFAULT || m.message == CELL_WDS_STOP_OWNED)) {
		wds_reply(link, &m, complete(&m, length));
		return;
	}
	if (i == CELL_WDS && reply && m.message == messages[CELL_WDS_SETTINGS].request)
		i = CELL_WDS_SETTINGS;
	if (i == CELL_IMSA && link->remote[CELL_IMS_REG] &&
	    m.message == (reply ? messages[CELL_IMS_REG].request : messages[CELL_IMS_REG].indication))
		i = CELL_IMS_REG;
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
	else if (i == CELL_IMS_REG)
		valid = ims_registration(&m, s);
	else if (i == CELL_WDS_SETTINGS)
		valid = current_settings(&m, link);
	else if (!v)
		goto invalid;
	else if (i == CELL_VOICE)
		valid = call_status(v, n, s);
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
			cell_map_unbind(link, link->map.generation);
		valid = 1;
	}
	if (valid) {
		if ((i == CELL_UIM && (s->sim != SIM_READY || !reply)) ||
		    (i == CELL_NAS && (s->serving.registration != REG_REGISTERED || s->serving.packet != PS_ATTACHED)))
			invalidate(link, i);
		/* An indication supersedes the unanswered snapshot. */
		link->waiting[i] = 0;
		s->source[i] = CELL_VALID;
		if (i == CELL_WDS)
			wds_status(link);
		return;
	}
invalid:
	invalidate(link, i);
	clear_source(link, i, CELL_MALFORMED);
}

static int query(struct cell_link *link, enum cell_source i)
{
	if (!link || (unsigned)i >= CELL_STATUS_COUNT || !messages[i].request ||
	    !link->remote[i] || link->waiting[i])
		return -1;
	/* Do not reuse an outstanding transaction on the shared IMSA port,
	 * even after the 16-bit QMI transaction field wraps. */
	uint16_t other = i == CELL_IMSA ? link->waiting[CELL_IMS_REG] :
			 i == CELL_IMS_REG ? link->waiting[CELL_IMSA] : 0;

	struct cell_action *action = cell_action_for(link->control, i == CELL_IMS_REG ? CELL_IMSA : i);
	clear_source(link, i, CELL_PENDING);
	do {
		link->serial++;
	} while (!link->serial || link->serial == other || (action && action->tid == link->serial));
	link->waiting[i] = link->serial;
	/* qmi-enums-wds.h:1439-1450: DNS, address, gateway, MTU and IP family. */
	unsigned size = i == CELL_WDS_SETTINGS ? CELL_WDS_FILTER_BYTES : 0;
	uint8_t get[QCOM_QMI_HEADER + CELL_WDS_FILTER_BYTES] = { QCOM_QMI_REQUEST, (uint8_t)link->serial,
		(uint8_t)(link->serial >> 8), messages[i].request, 0, size, 0, 0x10, 4, 0, 0x10, 0xa3, 0, 0 };
	unsigned client = i == CELL_IMS_REG ? CELL_IMSA : i == CELL_WDS_SETTINGS ? CELL_WDS : i;

	if (qcom_qrtr_send_data(&link->router, link->first_port + client, link->router.remote_node,
				link->remote[i], get, QCOM_QMI_HEADER + size)) {
		invalidate(link, i);
		clear_source(link, i, CELL_QUEUE_FULL);
		return -1;
	}
	return 0;
}

int cell_refresh(struct cell_link *link, enum cell_source i)
{
	if (i == CELL_WDS_SETTINGS || (i == CELL_WDS && link && (link->session.transaction || link->mux.transaction)))
		return -1;
	return query(link, i);
}

int cell_wds_request(struct cell_link *link, uint64_t generation)
{
	if (!link || link->map.exclusive || link->session.transaction ||
	    link->waiting[CELL_WDS_SETTINGS] || !link->remote[CELL_WDS_SETTINGS] ||
	    cell_bearer_state(&link->status) != CELL_BEARER_READY)
		return -1;
	struct cell_wds_session *s = &link->session;
	int reserved = s->phase == CELL_WDS_OWNED && s->first_settings && s->generation == generation;

	if (generation <= link->map.generation && !reserved)
		return -1;
	if (s->phase == CELL_WDS_OWNED) {
		s->generation = generation;
		s->first_settings = s->reconfigured = 0;
	}
	link->map = (struct cell_map_route){ .generation = generation };
	return query(link, CELL_WDS_SETTINGS);
}

const struct cell_ip_settings *cell_wds_current(const struct cell_link *link, uint64_t generation)
{
	if (!link || link->status.source[CELL_WDS_SETTINGS] != CELL_VALID ||
	    generation != link->map.generation || generation != link->settings.generation ||
	    cell_bearer_state(&link->status) != CELL_BEARER_READY)
		return NULL;
	return &link->settings;
}

void cell_expire(struct cell_link *link, enum cell_source i, uint16_t transaction)
{
	if (link && (unsigned)i < CELL_STATUS_COUNT && transaction && link->waiting[i] == transaction) {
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
	link->ports = CELL_SOURCES;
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

int cell_watch_voice(struct cell_link *link, uint32_t instance)
{
	if (!link || !link->router.send || link->ports != CELL_SOURCES ||
	    link->router.hello_received || link->router.remote_count ||
	    link->first_port > QCOM_QRTR_PORT_CTRL - CELL_VOICE_PORTS ||
	    qcom_qrtr_add_client(&link->router, link->first_port + CELL_VOICE, receive, link))
		return -1;
	link->instances[CELL_VOICE] = instance;
	link->ports = CELL_VOICE_PORTS;
	return 0;
}

int cell_receive(struct cell_link *link, const uint8_t *frame, uint32_t length)
{
	if (!link || !link->router.send || !frame)
		return -1;
	QcomQrtr *q = &link->router;

	if (qcom_qrtr_receive(q, frame, length))
		return -1;
	/* Unrelated announcements must not fill QCOM_QRTR_MAX_REMOTE. */
	uint32_t ports[CELL_STATUS_COUNT] = { 0 };
	unsigned kept = 0;
	for (unsigned j = 0; j < q->remote_count; j++) {
		if ((q->hello_received && q->remote[j].node != q->remote_node) ||
		    !q->remote[j].port || q->remote[j].port >= QCOM_QRTR_PORT_CTRL)
			continue;
		if (link->wda && q->remote[j].service == CELL_WDA_SERVICE &&
		    q->remote[j].instance == link->wda->instance) {
			q->remote[kept++] = q->remote[j];
			continue;
		}
		for (unsigned i = 0; i < link->ports; i++) {
			if (q->remote[j].service != messages[i].service || q->remote[j].instance != link->instances[i])
				continue;
			ports[i] = ports[i] ? QCOM_QRTR_PORT_CTRL : q->remote[j].port;
			q->remote[kept++] = q->remote[j];
			break;
		}
	}
	q->remote_count = kept;
	if (link->ports == CELL_VOICE_PORTS)
		ports[CELL_IMS_REG] = ports[CELL_IMSA];
	for (unsigned i = 0; i < CELL_STATUS_COUNT; i++) {
		if (i == CELL_WDS_SETTINGS) {
			/* WDS owns invalidation. Rediscovery must not opt out of the settings check. */
			link->remote[i] = link->remote[CELL_WDS];
			continue;
		}
		uint32_t server = q->hello_received && ports[i] != QCOM_QRTR_PORT_CTRL ? ports[i] : 0;

		if (link->remote[i] == server)
			continue;
		if (link->remote[i] && link->control)
			cell_control_lost(link, i);
		if (link->remote[i])
			invalidate(link, i);
		clear_source(link, i, server && i == CELL_VOICE ? CELL_PENDING : CELL_OFFLINE);
		link->remote[i] = server;
		if (server && messages[i].request)
			cell_refresh(link, i);
	}
	cell_wda_sync(link->wda);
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
	if (link) {
		cell_wda_close(link->wda);
		if (link->control)
			for (unsigned i = 0; i < link->ports; i++)
				if (link->remote[i])
					cell_control_lost(link, i);
		cell_map_unbind(link, link->map.generation);
		*link = (struct cell_link){ 0 };
	}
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
	if (s->source[CELL_WDS_SETTINGS] != CELL_OFFLINE &&
	    (s->source[CELL_WDS_SETTINGS] != CELL_VALID || !s->data_families))
		return CELL_DATA_UNKNOWN;
	unsigned configured = (network->ipv4 ? CELL_MAP_IPV4 : 0) | (network->ipv6 ? CELL_MAP_IPV6 : 0);

	if (s->data_families)
		configured &= s->data_families;
	return configured ? CELL_CONFIGURED : CELL_NO_IP;
}
