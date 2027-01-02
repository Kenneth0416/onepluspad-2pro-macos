/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Cellular.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Two real core routers, synthetic peer. The test queue has no OS transport. */
enum { LOCAL = 7, PEER = 9, FIRST = 60, SERVER = 80 };
static struct cell_link link;
static QcomQrtr peer;
static const uint32_t instances[] = { 0x102, 0x105, 0x108, 0x109, 0x10a };
static const unsigned services[] = { 11, 3, 1, 5, 33 };
static const unsigned gets[] = { 0x2f, 0x24, 0x22, 0x4a, 0x21 };
static const unsigned indications[] = { 0x32, 0x24, 0x22, 0x4b, 0x24 };
static unsigned sends, tid[CELL_SOURCES], reject, resumes;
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
	assert(packet[20] == 7 && packet[24] == PEER && packet[28] == SERVER + i);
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
	const uint8_t wms[] = { OK, 0x10, 1, 0, 4 };
	const uint8_t limited[] = { 1, 1, 0, 3 };
	const uint8_t ims[] = { OK, 0x10, 4, 0, 2, 0, 0, 0, 0x11, 4, 0, 1, 0, 0, 0,
				0x13, 4, 0, 1, 0, 0, 0, 0x14, 4, 0, 0, 0, 0, 0 };
	const uint8_t voice[] = { 0x11, 4, 0, 2, 0, 0, 0 };
	reply(CELL_WMS, wms, sizeof wms);
	assert(link.status.sms_transport == SMS_FULL);
	indicate(CELL_WMS, limited, sizeof limited);
	assert(link.status.sms_transport == SMS_LIMITED);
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
	ready();
	assert(!cell_map_bind(&link, &route));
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
	assert(cell_data_state(&link.status, &network) == CELL_CONFIGURED);
	assert(!cell_map_active(&link, 1));
	remove[36] = services[CELL_UIM];
	remove[40] = 2;
	remove[48] = SERVER + CELL_UIM;
	assert(!cell_receive(&link, remove, sizeof remove));
	assert(link.status.source[CELL_UIM] == CELL_OFFLINE && link.status.sim == SIM_UNKNOWN);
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
	map_frames();
	map_session();
	card_selection();
	serving_and_data();
	messaging_and_voice();
	transactions();
	field_errors();
	service_loss();
	flow_control();
	cycle();
	puts("cellular: QRTR, SIM, carrier, registration, WDS, MAP v1, WMS, IMSA and loss tests passed");
}
