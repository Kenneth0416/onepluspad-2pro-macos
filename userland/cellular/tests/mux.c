/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Dedicated in-memory QRTR clients with synthetic endpoints only. */
#include "CellularMux.h"
#include "CellularWda.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { LOCAL = 7, NODE = 9, FIRST = 60, SERVER = 80, CLIENT = FIRST + CELL_WDS };
static struct cell_link link;
static QcomQrtr peer;
static uint8_t hello[64];
static unsigned hello_size, allow, sends, family;
static const uint8_t ok[] = { 2,4,0,0,0,0,0 };
static const uint8_t failed[] = { 2,4,0,1,0,26,0 };
static const struct cell_mux_target v4 = { 4, 0x12345678, 9, CELL_MAP_IPV4 };

static int approve(void *owner, enum cell_wds_action action, uint64_t generation)
{
	assert(owner == &peer && generation);
	return (unsigned)action == allow;
}
static const struct cell_wds_provider p = { &peer, approve }, other = { &peer, approve };

static int out(void *ctx, const uint8_t *packet, uint32_t bytes)
{
	(void)ctx;
	if (packet[4] == QCOM_QRTR_HELLO) {
		assert(bytes <= sizeof hello);
		memcpy(hello, packet, bytes);
		hello_size = bytes;
		return 0;
	}
	const uint8_t *m = packet + QCOM_QRTR_HEADER;
	assert(packet[12] == CLIENT && packet[24] == NODE && packet[28] == SERVER && !m[0] && !m[4]);
	if (m[3] == 0x22 || m[3] == 0x2d)
		return 0;
	assert(cell_wds_queued(&link, m[1] | m[2] << 8, m[3]));
	if (m[3] == 0xa2) {
		const uint8_t expected[] = { 15,0,0x10,8,0,4,0,0,0,0x78,0x56,0x34,0x12,0x11,1,0,9 };
		assert(bytes == 56 && bytes <= sizeof ((struct cell_mpss_frame *)0)->bytes && packet[20] == 22);
		assert(!memcmp(m + 5, expected, sizeof expected));
	} else if (m[3] == 0x4d) {
		const uint8_t expected[] = { 4,0,1,1,0,family };
		assert(bytes == 44 && packet[20] == 11 && !memcmp(m + 5, expected, sizeof expected));
	} else {
		assert(m[3] == 0x20 && packet[20] == 7);
	}
	sends++;
	return 0;
}

static int in(void *ctx, const uint8_t *packet, uint32_t bytes)
{
	(void)ctx;
	return cell_receive(&link, packet, bytes);
}

static void message(uint16_t tid, uint8_t id, const uint8_t *tlvs, size_t n)
{
	uint8_t m[48] = { tid ? 2 : 4,tid,tid>>8,id,0,n,0 };
	assert(n <= sizeof m - 7);
	memcpy(m + 7, tlvs, n);
	assert(!qcom_qrtr_send_data(&peer, SERVER, LOCAL, CLIENT, m, n + 7));
}

static void status(uint8_t state)
{
	const uint8_t v[] = { 1,2,0,state,0 };
	message(0, 0x22, v, sizeof v);
}

static void setup(void)
{
	const uint32_t instances[CELL_SOURCES] = { [CELL_WDS] = 1 };

	sends = allow = 0;
	assert(!cell_start(&link, out, NULL, LOCAL, FIRST, instances));
	qcom_qrtr_init(&peer, NODE, in, NULL);
	assert(!qcom_qrtr_receive(&peer, hello, hello_size));
	assert(!qcom_qrtr_add_service(&peer, 1, 1, SERVER, NULL, NULL));
	link.status.sim = SIM_READY;
	link.status.serving.registration = REG_REGISTERED;
	link.status.serving.packet = PS_ATTACHED;
	link.status.source[CELL_UIM] = link.status.source[CELL_NAS] = CELL_VALID;
	status(PDN_DOWN);
}

static void run(enum cell_map_family f)
{
	setup();
	struct cell_mux_target t = v4;
	t.family = f;
	family = f == CELL_MAP_IPV4 ? 4 : 6;
	assert(cell_mux_bind(&link, &p, 1, t) < 0 && !sends);
	allow = 0xa2;
	status(PDN_UP);
	assert(cell_mux_bind(&link, &p, 1, t) < 0);
	status(PDN_DOWN);
	assert(!cell_mux_bind(&link, &p, 1, t) && sends == 1);
	uint16_t tid = link.mux.transaction;

	message(tid, 0xa2, ok, sizeof ok);
	assert(link.mux.phase == CELL_MUX_BINDING && cell_refresh(&link, CELL_WDS) < 0);
	assert(!cell_wds_submitted(&link, tid, 0xa2) && !cell_wds_queued(&link, tid, 0xa2));
	message(tid + 1, 0xa2, ok, sizeof ok);
	message(tid, 0x4d, ok, sizeof ok);
	allow = 0x20;
	assert(cell_wds_start(&link, &p, 1) < 0 && sends == 1);
	message(tid, 0xa2, ok, sizeof ok);
	assert(link.mux.phase == CELL_MUX_BOUND && cell_wds_start(&link, &p, 1) < 0);
	assert(cell_mux_set_family(&link, &p, 1) < 0);
	allow = 0x4d;
	assert(cell_mux_set_family(&link, &other, 1) < 0 && cell_mux_set_family(&link, &p, 2) < 0);
	assert(!cell_mux_set_family(&link, &p, 1) && sends == 2);
	assert(link.mux.transaction != tid);
	tid = link.mux.transaction;
	assert(!cell_wds_submitted(&link, tid, 0x4d));
	message(tid, 0x4d, ok, sizeof ok);
	allow = 0x20;
	assert(link.mux.phase == CELL_MUX_READY && sends == 2);
	assert(cell_wds_start(&link, &other, 1) < 0 && cell_wds_start(&link, &p, 2) < 0);
	assert(!cell_wds_start(&link, &p, 1) && sends == 3);
	assert(!cell_wds_submitted(&link, link.session.transaction, 0x20));
	status(PDN_UP);
	const uint8_t started[] = { 2,4,0,0,0,0,0,1,4,0,1,2,3,4 };
	message(link.session.transaction, 0x20, started, sizeof started);
	assert(link.session.phase == CELL_WDS_OWNED && link.waiting[CELL_WDS_SETTINGS]);
	const uint8_t ip4[] = { 2,4,0,0,0,0,0,0x2b,1,0,4,0x29,4,0,0xdc,5,0,0,
		0x1e,4,0,7,2,0,192,0x21,4,0,0,255,255,255 };
	const uint8_t ip6[] = { 2,4,0,0,0,0,0,0x2b,1,0,6,0x29,4,0,0xdc,5,0,0,
		0x25,17,0,0x20,1,0x0d,0xb8,0,0,0,0,0,0,0,0,0,0,0,7,64 };
	message(link.waiting[CELL_WDS_SETTINGS], 0x2d, family == 4 ? ip4 : ip6,
		family == 4 ? sizeof ip4 : sizeof ip6);
	assert(cell_wds_current(&link, 1));
	struct cell_map_route r = { .generation = 1, .local_node = LOCAL, .client_port = CLIENT,
		.peer_node = NODE, .server_port = SERVER, .wds_instance = 1, .exclusive = 1,
		.mux_id = 9, .format = CELL_MAP_PLAIN_V1,
		.rx = { 4096, 2, CELL_MAP_NO_PAD }, .tx = { 4096, 2, CELL_MAP_NO_PAD } };
	struct cell_wda w = { .link = &link, .generation = 1, .state = CELL_WDA_PLAIN,
		.endpoint = {4,0x12345678}, .node = NODE, .server = SERVER + 1,
		.rx_bytes = 4096, .tx_bytes = 4096, .rx_packets = 2, .tx_packets = 2 };
	assert(cell_map_bind(&link, &r) < 0);
	link.wda = &w;
	w.endpoint.interface_number++;
	assert(cell_map_bind(&link, &r) < 0);
	w.endpoint.interface_number--;
	r.mux_id++;
	assert(cell_map_bind(&link, &r) < 0);
	r.mux_id--;
	assert(!cell_map_bind(&link, &r));
	status(PDN_DOWN);
	assert(!cell_map_active(&link, 1) && !cell_mux_start_allowed(&link, &p, 1));
	link.wda = NULL;
}

int main(void)
{
	run(CELL_MAP_IPV4);
	run(CELL_MAP_IPV6);
	setup();
	allow = 0xa2;
	struct cell_mux_target bad = v4;
	bad.family = CELL_MAP_IPV4 | CELL_MAP_IPV6;
	assert(cell_mux_bind(&link, &p, 1, bad) < 0);
	bad = v4;
	bad.mux_id = 255;
	assert(cell_mux_bind(&link, &p, 1, bad) < 0 && !sends);
	assert(!cell_mux_bind(&link, &p, 1, v4));
	uint16_t tid = link.mux.transaction;
	cell_mux_timeout(&link, tid);
	assert(!cell_wds_queued(&link, tid, 0xa2));
	assert(!cell_mux_bind(&link, &p, 2, v4));
	tid = link.mux.transaction;
	assert(!cell_wds_submitted(&link, tid, 0xa2));
	message(tid, 0xa2, failed, sizeof failed);
	assert(link.mux.phase == CELL_MUX_REFUSED && !cell_mux_start_allowed(&link, &p, 2));
	assert(!cell_mux_bind(&link, &p, 3, v4));
	tid = link.mux.transaction;
	cell_wds_suspend(&link);
	assert(!cell_wds_queued(&link, tid, 0xa2) && !link.mux.transaction);
	puts("WDS MUX, IPv4/IPv6 selection, ownership, MAP limits and loss passed");
}
