/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Cellular.h"
#include "CellularSms.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Two real core routers, synthetic peer. The test queue has no OS transport. */
enum { LOCAL = 7, PEER = 9, FIRST = 60, SERVER = 80 };
static struct cell_link link;
static QcomQrtr peer;
static const uint32_t instances[] = { 0x102, 0x105, 0x108, 0x109, 0x10a };
static const unsigned services[] = { 11, 3, 1, 5, 33 };
static const unsigned gets[] = { 0x2f, 0x24, 0x22, 0x4a, 0x21, [CELL_IMS_REG] = 0x20 };
static const unsigned indications[] = { 0x32, 0x24, 0x22, 0x4b, 0x24, 0x2e };
static unsigned sends, tid[CELL_STATUS_COUNT], reject, resumes;
static uint8_t hello[64];
static uint32_t hello_size;

static int outgoing(void *unused, const uint8_t *packet, uint32_t n)
{
	(void)unused;
	if (reject)
		return -1;
	if (packet[4] == QCOM_QRTR_HELLO) {
		assert(n <= sizeof hello);
		memcpy(hello, packet, n);
		hello_size = n;
		return 0;
	}
	if (packet[4] == QCOM_QRTR_RESUME_TX) {
		resumes++;
		return 0;
	}
	unsigned i = packet[12] - FIRST;
	const uint8_t *q = packet + QCOM_QRTR_HEADER;

	assert(packet[4] == QCOM_QRTR_DATA && packet[8] == LOCAL && i < CELL_SOURCES);
	assert(packet[24] == PEER && packet[28] == SERVER + i);
	if (i == CELL_WDS && q[3] == 0x2d) {
		const uint8_t filter[] = { 0x2d, 0, 7, 0, 0x10, 4, 0, 0x10, 0xa3, 0, 0, 0, 0 };

		assert(n == QCOM_QRTR_HEADER + 16 && packet[20] == 14 && !q[0]);
		assert(!memcmp(q + 3, filter, sizeof filter));
		tid[CELL_WDS_SETTINGS] = q[1] | q[2] << 8;
		assert(tid[CELL_WDS_SETTINGS]);
		sends++;
		return 0;
	}
	assert(packet[20] == 7);
	if (i == CELL_IMSA && q[3] == 0x20)
		i = CELL_IMS_REG;
	assert(n == QCOM_QRTR_HEADER + 8 && !q[0] && q[3] == gets[i]);
	assert(!q[4] && !q[5] && !q[6] && !q[7]);
	tid[i] = q[1] | q[2] << 8;
	assert(tid[i]);
	sends++;
	return 0;
}

static int incoming(void *unused, const uint8_t *packet, uint32_t n)
{
	(void)unused;
	return cell_receive(&link, packet, n);
}

static void setup(void)
{
	sends = reject = 0;
	assert(!cell_start(&link, outgoing, NULL, LOCAL, FIRST, instances));
	qcom_qrtr_init(&peer, PEER, incoming, NULL);
	assert(!qcom_qrtr_receive(&peer, hello, hello_size));
	for (unsigned i = 0; i < QCOM_QRTR_MAX_REMOTE + 1; i++) {
		assert(!qcom_qrtr_add_service(&peer, 3, instances[1] + 1, 100 + i, NULL, NULL));
		assert(!qcom_qrtr_remove_port(&peer, 100 + i));
	}
	assert(!sends && !link.router.remote_count);
	for (unsigned i = 0; i < CELL_SOURCES; i++)
		assert(!qcom_qrtr_add_service(&peer, services[i], instances[i], SERVER + i, NULL, NULL));
	assert(sends == CELL_SOURCES);
	for (int i = 0; i < CELL_SOURCES; i++)
		assert(link.status.source[i] == CELL_PENDING);
}

static void send_qmi(unsigned i, unsigned src, unsigned transaction, unsigned type, unsigned id,
		     const uint8_t *tlvs, uint32_t n)
{
	uint8_t message[512] = { type, transaction, transaction >> 8, id, 0, n, n >> 8 };

	assert(n <= sizeof message - 7);
	memcpy(message + 7, tlvs, n);
	assert(!qcom_qrtr_send_data(&peer, src, LOCAL, FIRST + i, message, n + 7));
}

static void reply(unsigned i, const uint8_t *tlvs, uint32_t n)
{
	send_qmi(i, SERVER + i, tid[i], QCOM_QMI_RESPONSE, gets[i], tlvs, n);
}

static void indicate(unsigned i, const uint8_t *tlvs, uint32_t n)
{
	send_qmi(i, SERVER + i, 0, QCOM_QMI_INDICATION, indications[i], tlvs, n);
}

#define OK 2, 4, 0, 0, 0, 0, 0
#define SIM_APP(state) 2, state, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
static const uint8_t uim[] = {
	OK, 0x10, 49, 0, 0, 1, 255, 255, 255, 255, 255, 255, 2,
	1, 0, 0, 0, 0, 1, SIM_APP(1),
	1, 0, 0, 0, 0, 1, SIM_APP(7)
};
static const uint8_t nas[] = {
	OK, 1, 7, 0, 1, 0, 1, 2, 2, 8, 12,
	0x12, 8, 0, 0xe7, 3, 7, 0, 3, 'L', 'a', 'b',
	0x27, 5, 0, 0xe7, 3, 7, 0, 1
};
static const uint8_t wds[] = { OK, 1, 1, 0, 2 };
static const uint8_t failed[] = { 2, 4, 0, 1, 0, 3, 0 };
static const uint8_t off[] = { 1, 2, 0, 1, 0 };
static const uint8_t up[] = { 1, 2, 0, 2, 0 };
static const uint8_t changes[] = { 1, 2, 0, 2, 1 };
static const struct cell_network network = { 1, 0, 1 };

static void ready(void)
{
	setup();
	reply(CELL_WDS, wds, sizeof wds);
	reply(CELL_NAS, nas, sizeof nas);
	assert(cell_data_state(&link.status, &network) == CELL_DATA_UNKNOWN);
	reply(CELL_UIM, uim, sizeof uim);
	assert(link.status.sim == SIM_READY);
	assert(link.status.serving.registration == REG_REGISTERED);
	assert(link.status.serving.packet == PS_ATTACHED);
	assert(link.status.serving.radios == (RAT_LTE | RAT_NR));
	assert(link.status.serving.mcc == 999 && link.status.serving.mnc == 7);
	assert(link.status.serving.has_plmn && link.status.serving.mnc_digits == 3);
	assert(link.status.serving.name_length == 3 && !memcmp(link.status.serving.name, "Lab", 3));
	assert(link.status.bearer == PDN_UP);
	assert(cell_data_state(&link.status, &network) == CELL_CONFIGURED);
}

static const struct cell_map_route route = {
	.generation = 1, .local_node = LOCAL, .client_port = FIRST + CELL_WDS,
	.peer_node = PEER, .server_port = SERVER + CELL_WDS, .wds_instance = 0x108,
	.mux_id = 9, .mtu = 1500, .families = CELL_MAP_IPV4 | CELL_MAP_IPV6,
	.exclusive = 1, .format = CELL_MAP_PLAIN_V1,
	.rx = { 1504, 2, CELL_MAP_ALIGN4 }, .tx = { 1504, 2, CELL_MAP_ALIGN4 }
};

/* Only documentation addresses (RFC 5737 and RFC 3849). */
static const uint8_t ip4[] = {
	OK, 0x2b, 1, 0, 4, 0x29, 4, 0, 0xdc, 5, 0, 0,
	0x1e, 4, 0, 7, 2, 0, 192, 0x21, 4, 0, 0, 0xff, 0xff, 0xff,
	0x20, 4, 0, 1, 2, 0, 192, 0x15, 4, 0, 53, 100, 51, 198,
	0x16, 4, 0, 54, 113, 0, 203
};
#define DOC6(n) 0x20,1,0x0d,0xb8,0,0,0,0,0,0,0,0,0,0,0,n
static const uint8_t ip6[] = {
	OK, 0x2b, 1, 0, 6, 0x29, 4, 0, 0, 5, 0, 0,
	0x25, 17, 0, DOC6(7), 64, 0x26, 17, 0, DOC6(1), 128, 0x28, 16, 0, DOC6(53)
};

static void settings_reply(unsigned id, const uint8_t *data, uint32_t bytes)
{
	send_qmi(CELL_WDS, SERVER + CELL_WDS, id, QCOM_QMI_RESPONSE, 0x2d, data, bytes);
}

static uint64_t revoked;

static void cancel(struct cell_map_sink *sink, uint64_t generation)
{
	assert(sink->cancel == cancel && !link.sink && !cell_map_active(&link, generation));
	assert(!link.settings.mtu && !link.status.data_families && !revoked);
	revoked = generation;
}

static void ip_settings(void)
{
	struct cell_map_sink sink = { cancel };
	const struct cell_network ipv4 = { 1, 1, 0 };
	struct cell_map_route r = route;
	const struct cell_ip_settings *ip;
	unsigned i = CELL_WDS_SETTINGS;

	setup();
	assert(cell_wds_request(&link, 1) < 0);
	ready();
	r.mtu = r.families = 0;
	assert(cell_refresh(&link, i) < 0 && cell_wds_request(&link, 0) < 0);
	assert(!cell_wds_request(&link, 1) && cell_wds_request(&link, 2) < 0);
	assert(cell_map_bind(&link, &r) < 0);
	settings_reply(tid[i] + 1, ip4, sizeof ip4);
	assert(link.status.source[i] == CELL_PENDING && !cell_wds_current(&link, 1));
	settings_reply(tid[i], ip4, sizeof ip4);
	ip = cell_wds_current(&link, 1);
	assert(ip && ip->family == CELL_MAP_IPV4 && ip->prefix == 24 && ip->mtu == 1500);
	assert(!memcmp(ip->address, (uint8_t[]){ 192, 0, 2, 7 }, 4));
	assert(ip->has_gateway && ip->gateway[3] == 1 && ip->gateway_prefix == 24);
	assert(ip->dns_mask == 3 && ip->dns[0][0] == 198 && ip->dns[1][3] == 54);
	assert(!cell_wds_current(&link, 2) && cell_map_bind(&link, &route) < 0);
	r.mtu = 1499;
	assert(cell_map_bind(&link, &r) < 0);
	r.mtu = 0;
	assert(!cell_map_bind(&link, &r) && cell_map_active(&link, 1));
	assert(link.map.mtu == 1500 && link.map.families == CELL_MAP_IPV4);
	assert(cell_wds_request(&link, 2) < 0);
	assert(cell_data_state(&link.status, &ipv4) == CELL_CONFIGURED);
	assert(cell_data_state(&link.status, &network) == CELL_NO_IP);
	link.sink = &sink;
	indicate(CELL_WDS, changes, sizeof changes);
	assert(revoked == 1 && !link.sink);
	revoked = 0;
	assert(!cell_wds_current(&link, 1) && !link.settings.dns_mask && !link.settings.address[0]);
	assert(!cell_map_active(&link, 1) && cell_wds_request(&link, 2) < 0);
	indicate(CELL_WDS, up, sizeof up);
	assert(cell_data_state(&link.status, &ipv4) == CELL_DATA_UNKNOWN);
	assert(cell_wds_request(&link, 1) < 0 && !cell_wds_request(&link, 2));
	unsigned old = tid[i];
	indicate(CELL_WDS, off, sizeof off);
	indicate(CELL_WDS, up, sizeof up);
	assert(!cell_wds_request(&link, 3));
	settings_reply(old, ip4, sizeof ip4);
	assert(link.status.source[i] == CELL_PENDING);
	settings_reply(tid[i], ip6, sizeof ip6);
	ip = cell_wds_current(&link, 3);
	assert(ip && ip->family == CELL_MAP_IPV6 && ip->mtu == 1280 && ip->prefix == 64);
	assert(!memcmp(ip->address, (uint8_t[]){ DOC6(7) }, 16));
	assert(ip->gateway_prefix == 128 && ip->has_gateway && ip->gateway[15] == 1);
	assert(ip->dns_mask == 2 && ip->dns[1][15] == 53);
	assert(cell_map_bind(&link, &r) < 0);
	r.generation = 3;
	assert(!cell_map_bind(&link, &r) && cell_map_active(&link, 3));
	assert(cell_data_state(&link.status, &network) == CELL_CONFIGURED);
	link.sink = &sink;
	cell_map_unbind(&link, 2);
	assert(!revoked && link.sink == &sink && cell_wds_current(&link, 3));
	cell_map_unbind(&link, 3);
	cell_map_unbind(&link, 3);
	assert(revoked == 3 && !cell_wds_current(&link, 3) && !link.settings.address[0]);
	revoked = 0;
	assert(!cell_wds_request(&link, 4));
	settings_reply(tid[i], ip4, sizeof ip4);
	r.generation = 4;
	assert(!cell_map_bind(&link, &r));
	link.sink = &sink;
	cell_stop(&link);
	assert(revoked == 4 && !link.sink && !link.router.send);
}

static void settings_errors(void)
{
	const unsigned i = CELL_WDS_SETTINGS;
	uint8_t bad[sizeof ip6];

	ready();
	assert(!cell_wds_request(&link, 1));
	memcpy(bad, ip4, sizeof ip4);
	bad[28] = 1; /* non-contiguous mask */
	settings_reply(tid[i], bad, sizeof ip4);
	assert(link.status.source[i] == CELL_MALFORMED && !link.settings.mtu);
	assert(!cell_wds_request(&link, 2));
	memcpy(bad, ip6, sizeof ip6);
	bad[37] = 129;
	settings_reply(tid[i], bad, sizeof ip6);
	assert(link.status.source[i] == CELL_MALFORMED);
	assert(!cell_wds_request(&link, 3));
	bad[37] = 64;
	bad[15] = 4; /* IPv6 MTU below 1280 */
	settings_reply(tid[i], bad, sizeof ip6);
	assert(link.status.source[i] == CELL_MALFORMED);
	assert(!cell_wds_request(&link, 4));
	settings_reply(tid[i], failed, sizeof failed);
	assert(link.status.source[i] == CELL_REFUSED);
	assert(!cell_wds_request(&link, 5));
	cell_expire(&link, i, tid[i]);
	settings_reply(tid[i], ip4, sizeof ip4);
	assert(link.status.source[i] == CELL_EXPIRED && !cell_wds_current(&link, 5));
	reject = 1;
	assert(cell_wds_request(&link, 6) < 0 && link.status.source[i] == CELL_QUEUE_FULL);
	reject = 0;
	assert(cell_wds_request(&link, 6) < 0 && !cell_wds_request(&link, 7));
	memcpy(bad, ip4, sizeof ip4);
	memcpy(bad + sizeof ip4, ip6 + 18, 20); /* conflicting IPv6 address */
	settings_reply(tid[i], bad, sizeof ip4 + 20);
	assert(link.status.source[i] == CELL_MALFORMED);
	assert(!cell_wds_request(&link, 8));
	settings_reply(tid[i], ip4, 25); /* missing subnet mask */
	assert(link.status.source[i] == CELL_MALFORMED);
	assert(!cell_wds_request(&link, 9));
	assert(!cell_refresh(&link, CELL_WDS));
	reply(CELL_WDS, wds, sizeof wds);
	settings_reply(tid[i], ip4, sizeof ip4);
	assert(link.status.source[i] == CELL_STALE && !cell_wds_current(&link, 9));
	assert(!cell_wds_request(&link, 10));
	assert(!qcom_qrtr_add_service(&peer, 1, instances[CELL_WDS], 77, NULL, NULL));
	assert(!link.waiting[i] && !cell_wds_current(&link, 10) && link.status.source[i] == CELL_STALE);
}

static void map_frames(void)
{
	static const uint8_t v4[21] = { 0x45, 0, 0, 21 };
	static const uint8_t v6[40] = { 0x60, 0, 0, 0, 0, 0, 59 };
	static const uint8_t expected[72] = {
		3, 9, 0, 24, 0x45, 0, 0, 21, [28] = 0, 9, 0, 40, 0x60, [38] = 59
	};
	struct cell_ip_packet ip[] = { { v4, sizeof v4 }, { v6, sizeof v6 }, { v4, sizeof v4 } };
	struct cell_ip_packet received[3] = { 0 };
	uint8_t wire[100];

	ready();
	assert(!cell_map_bind(&link, &route));
	memset(wire, 0xaa, sizeof wire);
	assert(!cell_map_encode(&link, 1, ip, 3, wire, sizeof wire));
	assert(!cell_map_encode(&link, 1, ip, 2, wire, sizeof expected - 1));
	assert(wire[0] == 0xaa);
	assert(cell_map_encode(&link, 1, ip, 2, wire, sizeof wire) == sizeof expected);
	assert(!memcmp(wire, expected, sizeof expected) && wire[sizeof expected] == 0xaa);
	assert(!cell_map_decode(&link, 1, wire, sizeof expected, received, 1));
	/* Every truncated tail, including a partial MAP header, rejects the first IP too. */
	for (size_t n = 29; n < sizeof expected; n++)
		assert(!cell_map_decode(&link, 1, wire, n, received, 2));
	static const uint8_t bad[][2] = {
		{ 0, 0 }, { 0, 7 }, { 4, 0x44 }, { 4, 0x46 }, { 7, 20 },
		{ 28, 0x40 }, { 28, 0x80 }, { 28, 40 }, { 29, 8 }, { 30, 1 }, { 31, 0 },
		{ 32, 0x70 }, { 37, 1 }
	};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		wire[bad[i][0]] = bad[i][1];
		assert(!cell_map_decode(&link, 1, wire, sizeof expected, received, 2));
		wire[bad[i][0]] = expected[bad[i][0]];
	}
	memcpy(wire + sizeof expected, expected, 28);
	assert(!cell_map_decode(&link, 1, wire, sizeof wire, received, 3));
	assert(!received[0].data);
	assert(cell_map_decode(&link, 1, wire, sizeof expected, received, 2) == 2);
	assert(received[0].data == wire + 4 && received[0].length == sizeof v4);
	assert(received[1].data == wire + 32 && received[1].length == sizeof v6);
	assert(!cell_map_encode(&link, 1, received, 2, wire, sizeof wire));

	uint8_t mtu[1501] = { 0x45, 0, 5, 220 }, full[1504 + 28];
	struct cell_ip_packet large[] = { { mtu, 1500 }, ip[0] };

	assert(!cell_map_encode(&link, 1, large, 2, full, sizeof full));
	assert(cell_map_encode(&link, 1, large, 1, full, sizeof full) == 1504);
	assert(full[2] == 5 && full[3] == 220);
	memcpy(full + 1504, wire, 28);
	assert(!cell_map_decode(&link, 1, full, sizeof full, received, 2));
	assert(cell_map_decode(&link, 1, full, 1504, received, 1) == 1);
	mtu[3]++;
	large[0].length++;
	assert(!cell_map_encode(&link, 1, large, 1, full, sizeof full));

	struct cell_map_route next = route;
	next.generation++;
	next.tx.padding = next.rx.padding = CELL_MAP_NO_PAD;
	next.families = CELL_MAP_IPV4;
	cell_map_unbind(&link, 1);
	assert(!cell_map_bind(&link, &next));
	assert(!cell_map_decode(&link, 2, wire, 28, received, 1));
	assert(!cell_map_decode(&link, 2, wire + 28, 44, received, 1));
	assert(!cell_map_encode(&link, 2, ip, 2, wire, sizeof wire));
	assert(wire[0] == 3);
	assert(cell_map_encode(&link, 2, ip, 1, wire, sizeof wire) == 25);
	assert(!wire[0] && wire[3] == 21);
	assert(cell_map_decode(&link, 2, wire, 25, received, 1) == 1);
}

static void map_session(void)
{
	struct cell_map_route r = route;
	static const uint8_t ip[20] = { 0x45, 0, 0, 20 };
	struct cell_ip_packet packet = { ip, sizeof ip };
	uint8_t wire[24];

	setup();
	assert(cell_map_bind(&link, &r) < 0);
	ready();
	r.exclusive = 0;
	assert(cell_map_bind(&link, &r) < 0);
	r = route;
	r.mux_id = 0;
	assert(cell_map_bind(&link, &r) < 0);
	r.mux_id = 255;
	assert(cell_map_bind(&link, &r) < 0);
	r = route;
	r.server_port++;
	assert(cell_map_bind(&link, &r) < 0);
	r = route;
	r.format = 0;
	assert(cell_map_bind(&link, &r) < 0);
	r = route;
	r.rx.padding = 0;
	assert(cell_map_bind(&link, &r) < 0);
	r = route;
	assert(!cell_map_bind(&link, &r));
	assert(cell_map_encode(&link, 1, &packet, 1, wire, sizeof wire) == sizeof wire);
	r.generation++;
	assert(cell_map_bind(&link, &r) < 0);
	assert(!cell_refresh(&link, CELL_WDS));
	assert(!cell_map_active(&link, 1));
	reply(CELL_WDS, wds, sizeof wds);
	assert(cell_map_active(&link, 1));
	indicate(CELL_WDS, changes, sizeof changes);
	assert(cell_map_bind(&link, &r) < 0);
	indicate(CELL_WDS, up, sizeof up);
	assert(!cell_map_active(&link, 1) && cell_map_bind(&link, &route) < 0);
	assert(!cell_map_bind(&link, &r));
	cell_map_unbind(&link, 1);
	assert(cell_map_active(&link, 2));
	assert(!cell_map_decode(&link, 1, wire, sizeof wire, &packet, 1));
	assert(!cell_map_encode(&link, 1, &packet, 1, wire, sizeof wire));
	indicate(CELL_WDS, off, sizeof off);
	indicate(CELL_WDS, up, sizeof up);
	assert(!cell_map_active(&link, 2));
	r.generation++;
	assert(!cell_map_bind(&link, &r));
	assert(!cell_refresh(&link, CELL_WDS));
	cell_expire(&link, CELL_WDS, tid[CELL_WDS]);
	indicate(CELL_WDS, up, sizeof up);
	assert(!cell_map_active(&link, 3));
	r.generation++;
	assert(!cell_map_bind(&link, &r));
	cell_stop(&link);
	assert(!cell_map_active(&link, 4));
}

static void card_selection(void)
{
	ready();
	assert(!cell_map_bind(&link, &route));
	uint8_t v[sizeof uim];
	memcpy(v, uim, sizeof v);
	v[11] = 0; /* slot zero isn't ready */
	indicate(CELL_UIM, v + 7, sizeof v - 7);
	assert(link.status.sim == SIM_NOT_READY);
	assert(!cell_map_active(&link, 1));
	assert(cell_data_state(&link.status, &network) == CELL_SIM_UNREADY);
	assert(link.status.source[CELL_NAS] == CELL_STALE && link.status.source[CELL_WDS] == CELL_STALE);
	indicate(CELL_UIM, uim + 7, sizeof uim - 7);
	assert(link.status.sim == SIM_READY && cell_data_state(&link.status, &network) == CELL_DATA_UNKNOWN);
	v[11] = 1;
	v[sizeof v - 14] = 5; /* selected application is ISIM */
	indicate(CELL_UIM, v + 7, sizeof v - 7);
	assert(link.status.sim == SIM_NOT_READY);
	v[11] = v[10] = 255;
	indicate(CELL_UIM, v + 7, sizeof v - 7);
	assert(link.status.sim == SIM_UNKNOWN);
	uint8_t absent[] = { 0x10, 15, 0, 255, 255, 255, 255, 255, 255, 255, 255, 1, 0, 0, 0, 0, 0, 0 };
	indicate(CELL_UIM, absent, sizeof absent);
	assert(link.status.sim == SIM_ABSENT);
	assert(cell_data_state(&link.status, &network) == CELL_NO_SIM);
	uint8_t apps[] = { 0x10, 45, 0, 1, 0, 255, 255, 255, 255, 255, 255, 1,
		1, 0, 0, 0, 0, 2, 2, 1, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, SIM_APP(7) };
	indicate(CELL_UIM, apps, sizeof apps);
	assert(link.status.sim == SIM_READY);
	apps[3] = 0;
	indicate(CELL_UIM, apps, sizeof apps);
	assert(link.status.sim == SIM_NOT_READY);
	apps[24] = 250;
	indicate(CELL_UIM, apps, sizeof apps);
	assert(link.status.source[CELL_UIM] == CELL_MALFORMED);
}

static void serving_and_data(void)
{
	ready();
	struct cell_network net = { 0 };
	assert(cell_data_state(&link.status, NULL) == CELL_DATA_UNKNOWN);
	assert(cell_data_state(&link.status, &net) == CELL_NO_SERVICE);
	net.enabled = 1;
	assert(cell_data_state(&link.status, &net) == CELL_NO_IP);
	net.ipv4 = 1;
	assert(cell_data_state(&link.status, &net) == CELL_CONFIGURED);
	indicate(CELL_WDS, changes, sizeof changes);
	assert(cell_data_state(&link.status, &net) == CELL_RECONFIGURE);
	indicate(CELL_WDS, off, sizeof off);
	assert(cell_data_state(&link.status, &net) == CELL_NO_BEARER);
	indicate(CELL_WDS, up, sizeof up);
	assert(cell_data_state(&link.status, &net) == CELL_CONFIGURED);
	assert(!cell_map_bind(&link, &route));
	uint8_t serving[sizeof nas - 7];
	memcpy(serving, nas + 7, sizeof serving);
	serving[sizeof serving - 8] = 0x29;
	serving[sizeof serving - 1] = 0;
	indicate(CELL_NAS, serving, sizeof serving);
	assert(link.status.serving.mnc_digits == 2);
	serving[5] = 2;
	indicate(CELL_NAS, serving, sizeof serving);
	assert(cell_data_state(&link.status, &net) == CELL_NOT_ATTACHED);
	assert(!cell_map_active(&link, 1));
	assert(link.status.source[CELL_WDS] == CELL_STALE && link.status.bearer == PDN_UNKNOWN);
	serving[3] = REG_DENIED;
	indicate(CELL_NAS, serving, sizeof serving);
	assert(link.status.serving.registration == REG_DENIED && !link.status.serving.has_plmn);
	assert(!link.status.serving.name_length && !link.status.serving.name[0]);
	assert(cell_data_state(&link.status, &net) == CELL_NO_REGISTRATION);
	serving[3] = REG_SEARCHING;
	indicate(CELL_NAS, serving, 10);
	assert(link.status.serving.registration == REG_SEARCHING);
}

static void messaging_and_voice(void)
{
	ready();
	assert(link.status.sms_transport == SMS_UNKNOWN && link.status.ims.voice == IMS_UNKNOWN);
	assert(!cell_sms_ready(&link.status));
	const uint8_t wms[] = { OK, 0x10, 1, 0, 4 };
	const uint8_t limited[] = { 1, 1, 0, 3 };
	const uint8_t ims[] = { OK, 0x10, 4, 0, 2, 0, 0, 0, 0x11, 4, 0, 1, 0, 0, 0,
				0x13, 4, 0, 1, 0, 0, 0, 0x14, 4, 0, 0, 0, 0, 0 };
	const uint8_t voice[] = { 0x11, 4, 0, 2, 0, 0, 0 };
	reply(CELL_WMS, wms, sizeof wms);
	assert(link.status.sms_transport == SMS_FULL && cell_sms_ready(&link.status));
	assert(!cell_refresh(&link, CELL_WMS));
	assert(!cell_sms_ready(&link.status));
	reply(CELL_WMS, wms, sizeof wms);
	indicate(CELL_WDS, off, sizeof off);
	assert(cell_sms_ready(&link.status));
	indicate(CELL_WDS, up, sizeof up);
	indicate(CELL_WMS, limited, sizeof limited);
	assert(link.status.sms_transport == SMS_LIMITED && !cell_sms_ready(&link.status));
	reply(CELL_IMSA, ims, sizeof ims);
	assert(link.status.ims.sms == IMS_AVAILABLE && link.status.ims.sms_access == ACCESS_WWAN);
	assert(link.status.ims.voice == IMS_LIMITED && link.status.ims.voice_access == ACCESS_WLAN);
	indicate(CELL_IMSA, voice, sizeof voice);
	assert(link.status.ims.voice == IMS_AVAILABLE && link.status.ims.sms == IMS_UNKNOWN);
	assert(link.status.ims.voice_access == ACCESS_UNKNOWN);
	assert(!cell_refresh(&link, CELL_IMSA));
	reply(CELL_IMSA, failed, sizeof failed);
	assert(link.status.source[CELL_IMSA] == CELL_REFUSED && link.status.ims.voice == IMS_UNKNOWN);
	assert(cell_data_state(&link.status, &network) == CELL_CONFIGURED);
}

static void call_reports(void)
{
	const uint8_t registered[] = { OK, 0x12, 4, 0, 2, 0, 0, 0, 0x14, 4, 0, 1, 0, 0, 0 };
	const uint8_t no_voice[] = { OK, 0x11, 4, 0, 0, 0, 0, 0 };
	const uint8_t limited[] = { 0x11, 4, 0, 3, 0, 0, 0, 0x13, 4, 0, 2, 0, 0, 0 };
	uint8_t calls[] = { 1, 43, 0, 6,
		1, 3, 2, 1, 4, 0, 0, 2, 6, 0, 2, 2, 0, 0,
		3, 7, 0, 2, 99, 0, 0, 4, 9, 2, 1, 4, 0, 0,
		5, 3, 2, 2, 4, 0, 0, 6, 3, 10, 2, 4, 0, 0 };
	const uint8_t idle[] = { 1, 1, 0, 0 };
	const struct cell_status *s = &link.status;

	setup();
	assert(cell_watch_voice(&link, 0x107) < 0);
	assert(!qcom_qrtr_add_service(&peer, 9, 0x107, SERVER + CELL_VOICE, NULL, NULL));
	assert(!link.remote[CELL_VOICE] && !link.remote[CELL_IMS_REG] && sends == CELL_SOURCES);

	sends = 0;
	assert(!cell_start(&link, outgoing, NULL, LOCAL, FIRST, instances));
	assert(!cell_watch_voice(&link, 0x107) && cell_watch_voice(&link, 0x107) < 0);
	qcom_qrtr_init(&peer, PEER, incoming, NULL);
	assert(!qcom_qrtr_receive(&peer, hello, hello_size));
	assert(!qcom_qrtr_add_service(&peer, 9, 0x108, SERVER, NULL, NULL));
	assert(!link.remote[CELL_VOICE]);
	assert(!qcom_qrtr_add_service(&peer, 9, 0x107, SERVER + CELL_VOICE, NULL, NULL));
	assert(s->source[CELL_VOICE] == CELL_PENDING && cell_refresh(&link, CELL_VOICE) < 0 && !sends);
	assert(!qcom_qrtr_add_service(&peer, 33, instances[CELL_IMSA], SERVER + CELL_IMSA, NULL, NULL));
	assert(sends == 2 && tid[CELL_IMS_REG] != tid[CELL_IMSA]);
	send_qmi(CELL_IMSA, SERVER + CELL_IMSA, tid[CELL_IMS_REG], 2, 0x20, registered, sizeof registered);
	assert(s->ims_registration.state == IMS_REGISTERED && s->ims_registration.access == ACCESS_WWAN);
	assert(s->source[CELL_IMSA] == CELL_PENDING && s->ims.voice == IMS_UNKNOWN);
	reply(CELL_IMSA, no_voice, sizeof no_voice);
	assert(s->ims.voice == IMS_UNAVAILABLE && s->ims_registration.state == IMS_REGISTERED);
	assert(!cell_refresh(&link, CELL_IMS_REG));
	send_qmi(CELL_IMSA, SERVER + CELL_IMSA, 0, 4, 0x23, limited, sizeof limited);
	send_qmi(CELL_IMSA, SERVER + CELL_IMSA, tid[CELL_IMS_REG], 2, 0x20, registered, sizeof registered);
	assert(s->ims_registration.state == IMS_REG_LIMITED && s->ims_registration.access == ACCESS_IWLAN);

	send_qmi(CELL_VOICE, SERVER, 0, 4, 0x2e, calls, sizeof calls);
	assert(s->source[CELL_VOICE] == CELL_PENDING);
	indicate(CELL_VOICE, calls, sizeof calls);
	assert(s->source[CELL_VOICE] == CELL_VALID && s->calls.current == 4);
	assert(s->calls.count[CALL_ACTIVE][CALL_VOICE_IP][CALL_LTE] == 2);
	assert(s->calls.count[CALL_ENDED][CALL_VOICE_IP][CALL_LTE] == 1);
	assert(s->calls.count[CALL_HELD][CALL_VOICE][CALL_GSM] == 1);
	assert(s->calls.count[CALL_WAITING][CALL_VOICE][CALL_MODE_UNKNOWN] == 1);
	assert(!cell_refresh(&link, CELL_IMS_REG));
	cell_expire(&link, CELL_IMS_REG, tid[CELL_IMS_REG]);
	assert(s->ims_registration.state == IMS_REG_UNKNOWN && s->ims.voice == IMS_UNAVAILABLE);
	assert(s->calls.current == 4);

	calls[11] = 1; /* duplicate within the same snapshot */
	indicate(CELL_VOICE, calls, sizeof calls);
	assert(s->source[CELL_VOICE] == CELL_MALFORMED && !s->calls.current);
	calls[11] = 2;
	calls[3]++;
	indicate(CELL_VOICE, calls, sizeof calls);
	assert(s->source[CELL_VOICE] == CELL_MALFORMED);
	indicate(CELL_VOICE, idle, sizeof idle);
	assert(s->source[CELL_VOICE] == CELL_VALID && !s->calls.current);
	calls[3]--;
	indicate(CELL_VOICE, calls, sizeof calls);
	assert(!qcom_qrtr_add_service(&peer, 9, 0x107, 72, NULL, NULL));
	assert(s->source[CELL_VOICE] == CELL_OFFLINE && !s->calls.current);
	assert(s->source[CELL_IMSA] == CELL_VALID && sends == 4);
	link.serial = UINT16_MAX;
	assert(!cell_refresh(&link, CELL_IMSA) && tid[CELL_IMSA] == 1);
	link.serial = UINT16_MAX;
	assert(!cell_refresh(&link, CELL_IMS_REG) && tid[CELL_IMS_REG] == 2);
	assert(!qcom_qrtr_add_service(&peer, 33, instances[CELL_IMSA], 73, NULL, NULL));
	assert(s->source[CELL_IMSA] == CELL_OFFLINE && s->source[CELL_IMS_REG] == CELL_OFFLINE);
	assert(!link.waiting[CELL_IMSA] && !link.waiting[CELL_IMS_REG]);
}

static void transactions(void)
{
	setup();
	unsigned i = CELL_WDS;
	send_qmi(i, SERVER, tid[i], 2, gets[i], wds, sizeof wds);
	send_qmi(i, SERVER + i, tid[i] + 1, 2, gets[i], wds, sizeof wds);
	send_qmi(i, SERVER + i, tid[i], 2, gets[0], wds, sizeof wds);
	assert(link.status.source[i] == CELL_PENDING && cell_refresh(&link, i) == -1);
	indicate(i, off, sizeof off);
	reply(i, wds, sizeof wds);
	assert(link.status.bearer == PDN_DOWN);
	assert(!cell_refresh(&link, i));
	cell_expire(&link, i, tid[i] - 1);
	assert(link.status.source[i] == CELL_PENDING);
	cell_expire(&link, i, tid[i]);
	reply(i, wds, sizeof wds);
	assert(link.status.source[i] == CELL_EXPIRED && link.status.bearer == PDN_UNKNOWN);
	assert(!cell_refresh(&link, i));
	reply(i, failed, sizeof failed);
	assert(link.status.source[i] == CELL_REFUSED);
	reject = 1;
	assert(cell_refresh(&link, i) == -1 && link.status.source[i] == CELL_QUEUE_FULL);
	reject = 0;
	link.serial = UINT16_MAX;
	assert(!cell_refresh(&link, i) && tid[i] == 1);
	reply(i, wds, sizeof wds);
	assert(link.status.bearer == PDN_UP);
}

static void field_errors(void)
{
	setup();
	const uint8_t duplicate[] = { OK, 1, 1, 0, 2, 1, 1, 0, 1 };
	reply(CELL_WDS, duplicate, sizeof duplicate);
	assert(link.status.source[CELL_WDS] == CELL_MALFORMED);
	for (size_t i = 0; i < sizeof uim; i++) {
		if (i)
			assert(!cell_refresh(&link, CELL_UIM));
		reply(CELL_UIM, uim, i);
		assert(link.status.source[CELL_UIM] == CELL_MALFORMED);
	}
	uint8_t bad[sizeof nas];
	assert(link.status.source[CELL_NAS] == CELL_STALE);
	assert(!cell_refresh(&link, CELL_NAS));
	memcpy(bad, nas, sizeof nas);
	bad[24]++;
	reply(CELL_NAS, bad, sizeof bad);
	assert(link.status.source[CELL_NAS] == CELL_MALFORMED);
	assert(!cell_refresh(&link, CELL_NAS));
	memcpy(bad, nas, sizeof nas);
	bad[14]++;
	reply(CELL_NAS, bad, sizeof bad);
	assert(link.status.source[CELL_NAS] == CELL_MALFORMED);
}

static void service_loss(void)
{
	struct cell_map_route r = route;

	ready();
	r.mtu = r.families = 0;
	assert(!cell_wds_request(&link, 1));
	settings_reply(tid[CELL_WDS_SETTINGS], ip6, sizeof ip6);
	assert(!cell_map_bind(&link, &r));
	/* Ambiguity must never switch an established client to another instance. */
	assert(!qcom_qrtr_add_service(&peer, services[CELL_WDS], instances[CELL_WDS], 77, NULL, NULL));
	assert(link.status.source[CELL_WDS] == CELL_OFFLINE && link.status.bearer == PDN_UNKNOWN);
	uint8_t remove[] = {
		1,0,0,0, 5,0,0,0, PEER,0,0,0, 254,255,255,255,
		0,0,0,0, 20,0,0,0, LOCAL,0,0,0, 254,255,255,255,
		5,0,0,0, 1,0,0,0, 8,1,0,0, PEER,0,0,0, 77,0,0,0
	};
	unsigned previous = tid[CELL_WDS];
	assert(!cell_receive(&link, remove, sizeof remove));
	assert(link.status.source[CELL_WDS] == CELL_PENDING && tid[CELL_WDS] != previous);
	send_qmi(CELL_WDS, SERVER + CELL_WDS, previous, 2, gets[CELL_WDS], wds, sizeof wds);
	assert(link.status.source[CELL_WDS] == CELL_PENDING);
	reply(CELL_WDS, wds, sizeof wds);
	assert(!cell_map_active(&link, 1) && !cell_wds_current(&link, 1));
	assert(link.status.source[CELL_WDS_SETTINGS] == CELL_STALE && !link.settings.mtu);
	assert(cell_data_state(&link.status, &network) == CELL_DATA_UNKNOWN);
	r.generation = 2;
	assert(cell_map_bind(&link, &r) < 0 && !cell_wds_request(&link, 2));
	settings_reply(tid[CELL_WDS_SETTINGS], ip6, sizeof ip6);
	assert(!cell_map_bind(&link, &r) && cell_data_state(&link.status, &network) == CELL_CONFIGURED);
	remove[36] = services[CELL_UIM];
	remove[40] = 2;
	remove[48] = SERVER + CELL_UIM;
	assert(!cell_receive(&link, remove, sizeof remove));
	assert(link.status.source[CELL_UIM] == CELL_OFFLINE && link.status.sim == SIM_UNKNOWN);
	assert(!cell_wds_current(&link, 2) && !link.settings.mtu && !cell_map_active(&link, 2));
	assert(link.status.source[CELL_NAS] == CELL_STALE && link.status.source[CELL_WDS] == CELL_STALE);
}

static void flow_control(void)
{
	ready();
	uint8_t frame[] = {
		1,0,0,0, 1,0,0,0, PEER,0,0,0, SERVER + CELL_WDS,0,0,0,
		1,0,0,0, 12,0,0,0, LOCAL,0,0,0, FIRST + CELL_WDS,0,0,0,
		4,0,0,0x22,0,5,0, 1,2,0,1,0
	};
	reject = 1;
	assert(cell_receive(&link, frame, sizeof frame) == 1);
	assert(link.status.bearer == PDN_DOWN);
	assert(cell_flush(&link) == 1 && !resumes);
	reject = 0;
	assert(!cell_flush(&link) && resumes == 1);
	assert(!cell_flush(&link) && resumes == 1);
}

static void cycle(void)
{
	ready();
	uint8_t bye[] = {
		1,0,0,0, 3,0,0,0, PEER,0,0,0, 254,255,255,255,
		0,0,0,0, 4,0,0,0, LOCAL,0,0,0, 254,255,255,255, 3,0,0,0
	};
	assert(cell_receive(&link, bye, sizeof bye - 1) == -1);
	assert(!cell_receive(&link, bye, sizeof bye));
	for (int i = 0; i < CELL_SOURCES; i++)
		assert(link.status.source[i] == CELL_OFFLINE);
	assert(!link.status.serving.has_plmn && link.status.sim == SIM_UNKNOWN);
	assert(cell_data_state(&link.status, &network) == CELL_DATA_UNKNOWN);
	assert(cell_refresh(&link, CELL_NAS) == -1);
	cell_stop(&link);
	assert(cell_receive(&link, bye, sizeof bye) == -1);
}

int main(void)
{
	assert(cell_start(NULL, outgoing, NULL, LOCAL, FIRST, instances) == -1);
	assert(cell_start(&link, outgoing, NULL, LOCAL, UINT32_MAX, instances) == -1);
	ip_settings();
	settings_errors();
	map_frames();
	map_session();
	card_selection();
	serving_and_data();
	messaging_and_voice();
	call_reports();
	transactions();
	field_errors();
	service_loss();
	flow_control();
	cycle();
	puts("cellular: QRTR, SIM, carrier, registration, WDS settings, MAP v1, WMS, IMSA, VOICE and loss tests passed");
}
