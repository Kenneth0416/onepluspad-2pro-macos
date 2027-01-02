/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularWda.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Two in-memory QRTR endpoints. Synthetic endpoint numbers only. */
enum { LOCAL = 7, PEER = 9, FIRST = 60, PORT = 70, SERVER = 81, INSTANCE = 0x106 };
static struct cell_link link;
static struct cell_wda wda;
static QcomQrtr peer;
static uint8_t hello[64];
static unsigned hello_bytes, blocked, queries;
static const struct cell_wda_endpoint ep = { 4, 0x12345678 };
#define U(tag, n) tag,4,0,(n)&255,(n)>>8,0,0
static const uint8_t format[] = { U(2,0), 0x10,1,0,0, U(0x11,2), U(0x12,5), U(0x13,5),
	U(0x15,4), U(0x16,8192), U(0x17,2), U(0x18,4096), U(0x1a,0), 0x1b,1,0,0 };

static int out(void *arg, const uint8_t *frame, uint32_t n)
{
	(void)arg;
	if (frame[4] == QCOM_QRTR_HELLO) {
		assert(n <= sizeof hello);
		memcpy(hello, frame, n);
		hello_bytes = n;
		return 0;
	}
	const uint8_t *m = frame + QCOM_QRTR_HEADER;
	const uint8_t expected[] = { 0x21,0,11,0,0x10,8,0,4,0,0,0,0x78,0x56,0x34,0x12 };
	assert(frame[4] == 1 && frame[12] == PORT && frame[20] == 18 && frame[28] == SERVER);
	assert(!m[0] && n == 52 && !memcmp(m + 3, expected, sizeof expected));
	queries++;
	if (blocked)
		assert(cell_wda_enqueue(&wda, frame, n) == 1);
	return 0;
}

static int in(void *arg, const uint8_t *frame, uint32_t n)
{
	(void)arg;
	int rc = qcom_qrtr_receive(&link.router, frame, n);
	cell_wda_sync(&wda);
	return rc;
}

static void reply(uint16_t tid, uint32_t from, const uint8_t *tlvs, size_t n)
{
	uint8_t m[128] = { 2,tid,tid>>8,0x21,0,n,0 };
	assert(n <= sizeof m - 7);
	memcpy(m + 7, tlvs, n);
	assert(!qcom_qrtr_send_data(&peer, from, LOCAL, PORT, m, n + 7));
}

int main(void)
{
	uint32_t instances[CELL_SOURCES] = { [CELL_WDS] = 1 };
	struct cell_map_route route = {
		.generation = 8, .local_node = LOCAL, .client_port = FIRST + CELL_WDS, .peer_node = PEER,
		.server_port = 80, .wds_instance = 1, .exclusive = 1, .mux_id = 9, .format = CELL_MAP_PLAIN_V1,
		.rx = { 8192, 4, CELL_MAP_ALIGN4 }, .tx = { 8192, 8, CELL_MAP_ALIGN4 }
	};

	assert(!cell_start(&link, out, NULL, LOCAL, FIRST, instances));
	assert(cell_wda_open(&wda, &link, FIRST + CELL_VOICE, INSTANCE) < 0);
	assert(!qcom_qrtr_add_client(&link.router, PORT, NULL, NULL));
	assert(cell_wda_open(&wda, &link, PORT, INSTANCE) < 0);
	assert(!qcom_qrtr_remove_port(&link.router, PORT));
	assert(!cell_wda_open(&wda, &link, PORT, INSTANCE));
	qcom_qrtr_init(&peer, PEER, in, NULL);
	assert(!qcom_qrtr_receive(&peer, hello, hello_bytes));
	assert(!qcom_qrtr_add_service(&peer, CELL_WDA_SERVICE, INSTANCE + 1, SERVER + 1, NULL, NULL));
	assert(!wda.server && !queries);
	assert(!qcom_qrtr_add_service(&peer, CELL_WDA_SERVICE, INSTANCE, SERVER, NULL, NULL));
	assert(wda.server == SERVER && cell_wda_query(&wda, 8, ep) < 0);
	link.status = (struct cell_status){
		.source = { CELL_VALID,CELL_VALID,CELL_VALID,[CELL_WDS_SETTINGS] = CELL_VALID },
		.sim = SIM_READY, .serving = { .registration = REG_REGISTERED, .packet = PS_ATTACHED },
		.bearer = PDN_UP
	};
	link.settings = (struct cell_ip_settings){ .generation = 8, .family = CELL_MAP_IPV4, .mtu = 1500 };
	link.map.generation = 8;
	link.remote[CELL_WDS] = 80;
	assert(cell_wda_query(&wda, 7, ep) < 0);
	assert(cell_wda_query(&wda, 8, (struct cell_wda_endpoint){0}) < 0 && !queries);
	blocked = 1;
	assert(!cell_wda_query(&wda, 8, ep) && wda.query.length == 52);
	uint16_t stale = wda.transaction;
	reply(stale, SERVER, format, sizeof format);
	assert(wda.state == CELL_WDA_PENDING);
	cell_wda_timeout(&wda, stale);
	assert(wda.state == CELL_WDA_EXPIRED && !wda.query.length);
	blocked = 0;
	const uint8_t failed[] = { 2,4,0,1,0,3,0 };

	assert(!cell_wda_query(&wda, 8, ep));
	reply(wda.transaction, SERVER, failed, sizeof failed);
	assert(wda.state == CELL_WDA_REFUSED && !wda.rx_bytes);
	for (unsigned i = 0; i < 7; i++) {
		uint8_t bad[sizeof format + 7];
		memcpy(bad, format, sizeof format);
		size_t n = sizeof format;

		switch (i) {
		case 0: bad[14] = 1; break; /* Ethernet */
		case 1: bad[21] = 8; break; /* QMAP v4 */
		case 2: bad[28] = 9; break; /* QMAP v5 */
		case 3: bad[10] = 1; break; /* QoS header */
		case 4: bad[n - 1] = 1; break; /* flow control */
		case 5: n -= 4; break; /* missing confirmation */
		case 6: memcpy(bad + n, format, 7); n += 7; break;
		}
		assert(!cell_wda_query(&wda, 8, ep));
		reply(wda.transaction, SERVER, bad, n);
		assert(wda.state == (i == 6 ? CELL_WDA_MALFORMED : CELL_WDA_UNSUPPORTED));
		assert(cell_wda_bind_map(&wda, ep, &route) < 0);
	}
	assert(!cell_wda_query(&wda, 8, ep));
	reply(stale, SERVER, format, sizeof format);
	reply(wda.transaction, SERVER + 1, format, sizeof format);
	assert(wda.state == CELL_WDA_PENDING);
	reply(wda.transaction, SERVER, format, sizeof format);
	assert(wda.state == CELL_WDA_PLAIN);
	struct cell_wda_endpoint other = ep;
	other.interface_number++;
	assert(cell_wda_bind_map(&wda, other, &route) < 0);
	route.rx.bytes--;
	assert(cell_wda_bind_map(&wda, ep, &route) < 0);
	route.rx.bytes++;
	assert(!cell_wda_bind_map(&wda, ep, &route) && cell_map_active(&link, 8));
	assert(link.map.tx.bytes == 4096 && link.map.tx.packets == 2 && link.map.rx.packets == 4);
	assert(!qcom_qrtr_add_service(&peer, CELL_WDA_SERVICE, INSTANCE, SERVER + 2, NULL, NULL));
	assert(!wda.server && !wda.bound && !cell_map_active(&link, 8) && !link.settings.mtu);
	cell_wda_close(&wda);
	assert(!wda.link && wda.port == PORT && wda.instance == INSTANCE && wda.sequence == queries);
	puts("WDA endpoint, plain QMAP limits, stale replies, unsupported formats and route loss passed");
}
