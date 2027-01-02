/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Synthetic QRTR peer only. No OS, radio or network transport. */
#include "Cellular.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
enum { LOCAL = 7, PEER = 9, FIRST = 60, SERVER = 80, WDS = FIRST + CELL_WDS };
static struct cell_link link;
static QcomQrtr peer;
static uint8_t hello[64];
static unsigned hello_bytes, starts, stops, permit, reject;
static const uint8_t ok[] = { 2,4,0,0,0,0,0 }, handle[] = { 2,4,0,0,0,0,0,1,4,0,1,2,3,4 };
static const uint8_t connected[] = { 2,4,0,0,0,0,0,1,1,0,2 };
static const uint8_t ip[] = { 2,4,0,0,0,0,0,0x2b,1,0,4,0x29,4,0,0xdc,5,0,0,
			      0x1e,4,0,7,2,0,192,0x21,4,0,0,255,255,255 };

static int approve(void *owner, enum cell_wds_action action, uint64_t generation)
{
	assert(owner && (action == 0x20 || action == 0x21) && generation);
	return permit;
}
static struct cell_wds_provider p = { &peer, approve }, other = { &peer, approve };

static int out(void *arg, const uint8_t *frame, uint32_t bytes)
{
	(void)arg;
	if (reject)
		return -1;
	if (frame[4] == QCOM_QRTR_HELLO) {
		assert(bytes <= sizeof hello);
		memcpy(hello, frame, bytes);
		hello_bytes = bytes;
		return 0;
	}
	assert(frame[4] == QCOM_QRTR_DATA && frame[12] == WDS && frame[28] == SERVER);
	const uint8_t *m = frame + QCOM_QRTR_HEADER;
	assert(!m[0] && !m[4] && !m[6]);
	if (m[3] == 0x20) {
		assert(frame[20] == 7 && !m[5]);
		starts++;
	} else if (m[3] == 0x21) {
		assert(frame[20] == 14 && m[5] == 7 && !memcmp(m + 7, handle + 7, 7));
		stops++;
	} else
		assert(m[3] == 0x22 || m[3] == 0x2d);
	return 0;
}

static int in(void *arg, const uint8_t *frame, uint32_t bytes)
{
	(void)arg;
	return cell_receive(&link, frame, bytes);
}

static void send(unsigned tid, unsigned op, const uint8_t *v, size_t n)
{
	uint8_t data[64] = { tid ? QCOM_QMI_RESPONSE : QCOM_QMI_INDICATION, tid, tid >> 8, op, 0, n, 0 };
	assert(n <= sizeof data - 7);
	memcpy(data + 7, v, n);
	assert(!qcom_qrtr_send_data(&peer, SERVER, LOCAL, WDS, data, n + 7));
}
#define REPLY(t, op, v) send(t, op, v, sizeof(v))
static void status(uint8_t up, uint8_t reconfigure)
{
	const uint8_t v[] = { 1,2,0,up,reconfigure };
	REPLY(0, 0x22, v);
}

static void setup(void)
{
	const uint32_t instances[CELL_SOURCES] = { [CELL_WDS] = 1 };
	permit = 1;
	starts = stops = reject = 0;
	assert(!cell_start(&link, out, NULL, LOCAL, FIRST, instances));
	qcom_qrtr_init(&peer, PEER, in, NULL);
	assert(!qcom_qrtr_receive(&peer, hello, hello_bytes));
	assert(!qcom_qrtr_add_service(&peer, 1, 1, SERVER, NULL, NULL));
	link.status.sim = SIM_READY;
	link.status.source[CELL_UIM] = link.status.source[CELL_NAS] = CELL_VALID;
	link.status.serving.registration = REG_REGISTERED;
	link.status.serving.packet = PS_ATTACHED;
	status(PDN_DOWN, 0);
	assert(!starts && !stops);
}

static unsigned start(void)
{
	assert(!cell_wds_start(&link, &p, 1));
	unsigned tid = link.session.transaction;
	assert(cell_wds_queued(&link, tid, 0x20));
	REPLY(tid, 0x20, handle);
	assert(!link.session.handle && !cell_wds_submitted(&link, tid, 0x20));
	assert(!cell_wds_queued(&link, tid, 0x20) && cell_refresh(&link, CELL_WDS) < 0);
	return tid;
}

int main(void)
{
	setup();
	permit = 0;
	assert(cell_wds_start(&link, &p, 1) < 0 && !starts);
	permit = 1;
	status(PDN_UP, 0);
	assert(cell_wds_start(&link, &p, 1) < 0 && cell_wds_stop(&link, &p, 1) < 0);
	status(PDN_DOWN, 0);
	unsigned tid = start();
	status(PDN_UP, 0);
	REPLY(tid + 1, 0x20, handle);
	assert(!link.session.handle && cell_wds_stop(&link, &p, 1) < 0);
	REPLY(tid, 0x20, handle);
	assert(link.session.phase == CELL_WDS_OWNED && link.waiting[CELL_WDS_SETTINGS]);
	REPLY(link.waiting[CELL_WDS_SETTINGS], 0x2d, ip);
	struct cell_map_route r = { .generation = 1, .local_node = LOCAL, .client_port = WDS,
		.peer_node = PEER, .server_port = SERVER, .wds_instance = 1, .mux_id = 9,
		.exclusive = 1, .format = CELL_MAP_PLAIN_V1,
		.rx = { 1504, 1, CELL_MAP_NO_PAD }, .tx = { 1504, 1, CELL_MAP_NO_PAD } };
	assert(!cell_map_bind(&link, &r));
	status(PDN_UP, 1);
	assert(!cell_map_active(&link, 1) && cell_wds_stop(&link, &p, 1) < 0);
	status(PDN_UP, 0);
	assert(cell_wds_stop(&link, &p, 1) < 0 && !cell_wds_request(&link, 2));
	REPLY(link.waiting[CELL_WDS_SETTINGS], 0x2d, ip);
	assert(cell_wds_stop(&link, &other, 2) < 0 && cell_wds_stop(&link, &p, 1) < 0);
	permit = 0;
	assert(cell_wds_stop(&link, &p, 2) < 0 && !stops);
	permit = 1;
	reject = 1;
	assert(cell_wds_stop(&link, &p, 2) < 0 && !stops);
	reject = 0;
	assert(!cell_wds_stop(&link, &p, 2) && !cell_wds_current(&link, 2));
	tid = link.session.transaction;
	assert(!cell_wds_submitted(&link, tid, 0x21));
	REPLY(tid, 0x21, ok);
	assert(link.session.phase == CELL_WDS_ENDED && starts == 1 && stops == 1);
	REPLY(link.waiting[CELL_WDS], 0x22, connected);
	assert(cell_wds_stop(&link, &p, 2) < 0 && !link.session.handle);

	const uint8_t global[] = { 2,4,0,0,0,0,0,1,4,0,255,255,255,255 };
	const uint8_t no_effect[] = { 2,4,0,1,0,26,0 };
	for (unsigned i = 0; i < 7; i++) {
		setup();
		tid = start();
		switch (i) {
		case 0: REPLY(tid, 0x20, global); break;
		case 1: REPLY(tid, 0x20, no_effect); break;
		case 2: REPLY(tid, 0x20, ok); break;
		case 3: cell_wds_timeout(&link, tid); break;
		case 4: cell_wds_suspend(&link); break;
		case 5: status(PDN_DOWN, 0); break;
		case 6: assert(!qcom_qrtr_add_service(&peer, 1, 1, SERVER + 1, NULL, NULL)); break;
		}
		REPLY(tid, 0x20, handle);
		assert(!link.session.handle && cell_wds_stop(&link, &p, 1) < 0 && !stops);
	}
	setup();
	tid = start();
	REPLY(tid, 0x20, handle);
	assert(link.waiting[CELL_WDS]);
	REPLY(link.waiting[CELL_WDS], 0x22, connected);
	assert(!cell_wds_stop(&link, &p, 1));
	tid = link.session.transaction;
	status(PDN_DOWN, 0);
	assert(!cell_wds_queued(&link, tid, 0x21));
	status(PDN_UP, 0);
	assert(cell_wds_stop(&link, &p, 1) < 0);
	puts("WDS explicit default sessions, exclusive handle, MAP, stale replies and cancellation passed");
}
