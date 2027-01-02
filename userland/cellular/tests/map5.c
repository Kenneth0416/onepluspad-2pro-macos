/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularUplink.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct cell_link link;
static struct cell_wda wda;
static QcomQrtr peer;
static uint8_t hello[64];
static uint32_t bytes;
static const struct cell_wda_endpoint ep = { 4, 5 };

static int output(void *owner, const uint8_t *frame, uint32_t n)
{
	(void)owner;
	if (frame[4] == QCOM_QRTR_HELLO) {
		assert(n <= sizeof hello);
		memcpy(hello, frame, n);
		bytes = n;
	} else {
		assert(frame[28] == 81 && frame[QCOM_QRTR_HEADER + 3] == 0x21);
	}
	return 0;
}

static int input(void *owner, const uint8_t *frame, uint32_t n)
{
	(void)owner;
	return qcom_qrtr_receive(&link.router, frame, n);
}

#define U(tag, n) tag,4,0,(n)&255,(n)>>8,0,0
static enum cell_wda_state format(unsigned ul, unsigned dl, unsigned tx, unsigned rx)
{
	assert(!cell_wda_query(&wda, 8, ep));
	uint8_t m[] = { 2,wda.transaction,wda.transaction >> 8,0x21,0,0,0,
		U(2,0),0x10,1,0,0,U(0x11,2),U(0x12,ul),U(0x13,dl),
		U(0x15,2),U(0x16,rx),U(0x17,2),U(0x18,tx),U(0x1a,0),0x1b,1,0,0 };
	m[5] = sizeof m - QCOM_QMI_HEADER;
	assert(!qcom_qrtr_send_data(&peer, 81, 7, 70, m, sizeof m));
	return wda.state;
}

static void frames(enum cell_map_family family)
{
	uint8_t ip[1500] = { 0x45,0,0,21 }, wire[1508], rx[104] = { 0 };
	unsigned n = family == CELL_MAP_IPV4 ? 21 : 41;
	if (family == CELL_MAP_IPV6) {
		ip[0] = 0x60;
		ip[3] = 0;
		ip[5] = 1;
	}
	struct cell_ip_packet p[2] = { {ip,n}, {ip,n} }, views[2] = { 0 };
	const uint8_t expected[] = { 0x40,9,0,n,4,0,0,0 };
	unsigned frame = 8 + n, padded = frame + 3;

	wire[0] = 42;
	assert(!cell_map_encode(&link, 8, p, 2, wire, 2 * frame - 1) && wire[0] == 42);
	assert(cell_map_encode(&link, 8, p, 2, wire, sizeof wire) == 2 * frame);
	assert(!memcmp(wire, expected, 8) && !memcmp(wire + 8, ip, n));
	assert(!memcmp(wire, wire + frame, frame));
	assert(cell_map_validate_tx(&link, 8, wire, 2 * frame) == 1);
	assert(!cell_map_validate_tx(&link, 7, wire, 2 * frame));
	assert(!cell_map_validate_tx(&link, 8, wire, 2 * frame - 1));
	assert(!cell_map_decode(&link, 8, wire, 2 * frame, views, 2));
	const unsigned invalid[] = { 1,3,4,5,8 };
	for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
		uint8_t *field = wire + frame + invalid[i];
		*field ^= 0x80;
		assert(!cell_map_validate_tx(&link, 8, wire, 2 * frame));
		*field ^= 0x80;
	}
	memcpy(wire + 2 * frame, wire, frame);
	assert(!cell_map_validate_tx(&link, 8, wire, 3 * frame));
	memcpy(rx, wire, frame);
	rx[0] |= 3;
	rx[3] += 3;
	memcpy(rx + padded, rx, padded);
	rx[padded + 5] = 0x80; /* Both values deliver only the IP bytes. */
	assert(!cell_map_decode(&link, 8, rx, 2 * padded, views, 1));
	for (unsigned i = 1; i < padded; i++)
		assert(!cell_map_decode(&link, 8, rx, padded + i, views, 2));
	const uint8_t bad[][2] = { {0,3},{0,0xc3},{0,0x7f},{1,8},{3,n+7},
		{4,2},{4,5},{4,6},{5,1},{5,0x20},{6,1},{7,1} };
	for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		uint8_t *field = rx + padded + bad[i][0], old = *field;
		*field = bad[i][1];
		assert(!cell_map_decode(&link, 8, rx, 2 * padded, views, 2) && !views[0].data);
		*field = old;
	}
	assert(cell_map_decode(&link, 8, rx, 2 * padded, views, 2) == 2);
	assert(views[0].length == n && views[0].data == rx + 8);
	assert(views[1].length == n && views[1].data == rx + padded + 8);
	unsigned at = family == CELL_MAP_IPV4 ? 2 : 4, len = family == CELL_MAP_IPV4 ? 1500 : 1460;
	ip[at] = len >> 8;
	ip[at + 1] = (uint8_t)len;
	p[0].length = sizeof ip;
	assert(cell_map_encode(&link, 8, p, 1, wire, sizeof wire) == sizeof wire);
	assert(cell_map_validate_tx(&link, 8, wire, sizeof wire));
	wire[5] = 0x80;
	assert(!cell_map_validate_tx(&link, 8, wire, sizeof wire));
	assert(cell_map_decode(&link, 8, wire, sizeof wire, views, 1) == 1);
}

static void exercise(enum cell_map_family family, int v5)
{
	uint32_t ids[CELL_SOURCES] = { [CELL_WDS] = 1 };
	struct cell_map_route r = { .generation = 8, .local_node = 7, .client_port = 60 + CELL_WDS,
		.peer_node = 9, .server_port = 80, .wds_instance = 1, .mux_id = 9, .exclusive = 1,
		.format = CELL_MAP_CSUM_V5, .rx = { 1508,2,CELL_MAP_ALIGN4 }, .tx = { 2048,3,CELL_MAP_NO_PAD } };

	assert(!cell_start(&link, output, NULL, 7, 60, ids));
	assert(!cell_wda_open(&wda, &link, 70, 6));
	qcom_qrtr_init(&peer, 9, input, NULL);
	assert(!qcom_qrtr_receive(&peer, hello, bytes));
	assert(!qcom_qrtr_add_service(&peer, CELL_WDA_SERVICE, 6, 81, NULL, NULL));
	link.status = (struct cell_status){ .sim = SIM_READY, .bearer = PDN_UP,
		.source = { CELL_VALID,CELL_VALID,CELL_VALID,[CELL_WDS_SETTINGS] = CELL_VALID },
		.serving = { .registration = REG_REGISTERED, .packet = PS_ATTACHED } };
	link.settings = (struct cell_ip_settings){ .generation = 8, .family = family, .mtu = 1500 };
	link.map.generation = 8;
	link.remote[CELL_WDS] = 80;
	assert(cell_map_bind(&link, &r) < 0);
	if (!v5) {
		uint8_t ip[21] = { 0x45,0,0,21 }, batch[56];
		struct cell_ip_packet packet = { ip, sizeof ip }, received[2];

		r.format = CELL_MAP_PLAIN_V1;
		r.tx = (struct cell_map_limit){ 1508,1,CELL_MAP_ALIGN4 };
		assert(format(5,5,1508,1508) == CELL_WDA_PLAIN);
		assert(!cell_wda_bind_map(&wda, ep, &r));
		assert(cell_map_encode(&link, 8, &packet, 1, batch, sizeof batch) == 28);
		assert(cell_map_validate_tx(&link, 8, batch, 28));
		memcpy(batch + 28, batch, 28);
		assert(!cell_map_validate_tx(&link, 8, batch, sizeof batch));
		assert(cell_map_decode(&link, 8, batch, sizeof batch, received, 2) == 2);
		batch[27] = 1;
		assert(!cell_map_validate_tx(&link, 8, batch, 28));
		cell_stop(&link);
		return;
	}
	assert(format(9,5,1508,1508) == CELL_WDA_UNSUPPORTED);
	assert(format(9,9,1507,1508) == CELL_WDA_UNSUPPORTED);
	assert(format(9,9,1508,1507) == CELL_WDA_UNSUPPORTED);
	assert(format(5,5,1508,1508) == CELL_WDA_PLAIN && cell_wda_bind_map(&wda, ep, &r) < 0);
	assert(format(9,9,1508,1508) == CELL_WDA_CSUM_V5);
	assert(cell_map_bind(&link, &r) < 0);
	r.format = CELL_MAP_PLAIN_V1;
	assert(cell_map_bind(&link, &r) < 0 && cell_wda_bind_map(&wda, ep, &r) < 0);
	r.format = CELL_MAP_CSUM_V5;
	r.tx.padding = CELL_MAP_ALIGN4;
	assert(cell_wda_bind_map(&wda, ep, &r) < 0);
	r.tx.padding = CELL_MAP_NO_PAD;
	assert(cell_wda_bind_map(&wda, (struct cell_wda_endpoint){4,6}, &r) < 0);
	assert(!cell_wda_bind_map(&wda, ep, &r) && link.map.tx.bytes == 1508 && link.map.tx.packets == 2);
	frames(family);
	const uint32_t gone[] = { 1,QCOM_QRTR_DEL_SERVER,9,QCOM_QRTR_PORT_CTRL,0,20,7,QCOM_QRTR_PORT_CTRL,
		QCOM_QRTR_DEL_SERVER,CELL_WDA_SERVICE,6,9,81 };
	assert(!input(NULL, (const uint8_t *)gone, sizeof gone));
	cell_wda_sync(&wda);
	assert(!cell_map_active(&link, 8) && !wda.bound && !link.map.exclusive);
	cell_stop(&link);
}

int main(void)
{
	exercise(CELL_MAP_IPV4, 0);
	exercise(CELL_MAP_IPV4, 1);
	exercise(CELL_MAP_IPV6, 1);
	puts("MAPv5 WDA, checksum-only headers, IPv4/IPv6 aggregates, limits and revocation passed");
}
