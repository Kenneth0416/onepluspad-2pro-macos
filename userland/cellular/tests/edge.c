/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularRuntime.h"
#include <assert.h>
#include <string.h>

/* In-memory uncached SMEM records, with the RX item published after VERSION. */
_Alignas(8) static uint32_t mem[0xa000 / 4];
static uint8_t storage[CELL_MPSS_INTENT_BYTES];
static struct cell_mpss_edge edge;
static unsigned calls, pumps, fail;
static uint64_t generation = 1;
static int locked, grants;
static int acquire(void)
{
	assert(!locked);
	if (!grants)
		return 0;
	return locked = 1;
}
static void release(void)
{
	assert(locked);
	locked = 0;
}

static uint32_t *item(unsigned id, unsigned bytes)
{
	uint32_t *part = mem + 0x1000 / 4, *p = part + part[3] / 4;

	p[0] = 0xa5a5 | (id << 16);
	p[1] = bytes;
	part[3] += 16 + bytes;
	return p + 4;
}

static int active(void *owner, uint64_t epoch) { return owner == &edge && epoch == generation; }
static void pump(void *owner) { assert(owner == &edge && edge.client.link.router.send); pumps++; }
static int ring(void *owner, uint32_t client, uint32_t signal)
{
	assert(owner == &edge && client == 2 && signal == 0);
	calls++;
	return fail;
}

static int reject(void *owner, enum cell_wds_action action, uint64_t g)
{
	(void)owner;
	(void)action;
	(void)g;
	assert(0 && "unsolicited bearer action");
	return 0;
}

static int configure(void *owner, const struct cell_ip_settings *ip)
{
	(void)owner;
	(void)ip;
	return -1;
}

static void revoke(void *owner, uint64_t g)
{
	(void)owner;
	(void)g;
}

static void change(void *owner, const struct cell_completion *result)
{
	assert(owner == &edge && result);
}

int main(void)
{
	struct cell_mpss_provider p = { &edge, { (uint8_t *)mem, sizeof mem }, 1, 1, 2, 0, active, ring, pump };
	const struct cell_mpss_route r = { 7, 60, { 1, 2, 3, 4, 5 } };
	uint32_t *toc = mem + 0x9000 / 4, *part = mem + 0x1000 / 4;

	toc[0] = 0x434f5424;
	toc[1] = toc[2] = 1;
	toc[8] = 0x1000;
	toc[9] = part[2] = part[4] = 0x8000;
	toc[11] = part[1] = 2u << 16;
	toc[12] = 8;
	part[0] = 0x54525024;
	part[3] = 32;
	assert(cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage));
	grants = 1;
	assert(cell_mpss_prepare(&p, acquire, release) && !locked && part[3] == 32);
	toc[11] = part[1] = 1u << 16;
	grants = 0;
	assert(cell_mpss_prepare(&p, acquire, release) && !locked && part[3] == 32);
	grants = 1;
	part[4] = 4096;
	assert(cell_mpss_prepare(&p, acquire, release) && !locked && part[3] == 32);
	part[4] = part[2];
	assert(!cell_mpss_prepare(&p, acquire, release) && !locked);
	assert(part[3] == 32 + 48 + 16 + 16384);
	assert(part[8] == (478u << 16 | 0xa5a5u) && part[20] == (479u << 16 | 0xa5a5u));
	uint32_t *d = part + 12, *tx = part + 24;
	tx[0] = 77;
	assert(!cell_mpss_prepare(&p, acquire, release) && !locked && tx[0] == 77);
	p.remote_pid = 2;
	assert(cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage));
	p.remote_pid = 1;
	p.generation = 2;
	assert(cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage));
	p.generation = 1;
	d[1] = 8;
	assert(cell_mpss_prepare(&p, acquire, release) && !locked && d[1] == 8 && tx[0] == 77);
	assert(cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage) && d[1] == 8 && !calls);
	d[1] = 0;
	assert(cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage - 1));
	assert(!cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage));
	assert(cell_mpss_edge_poll(&edge, 1) == CELL_MPSS_DOWN && !edge.glink.rx.data);
	assert(calls == 1 && d[1] == 8 && tx[0] == (QCOM_GLINK_VERSION | 1u << 16));
	uint32_t *rx = item(480, 4096);

	d[0] = d[1];
	rx[0] = QCOM_GLINK_VERSION_ACK | 1u << 16;
	rx[1] = QCOM_GLINK_FEATURE_INTENT_REUSE;
	rx[2] = QCOM_GLINK_OPEN | 7u << 16;
	rx[3] = sizeof "IPCRTR";
	memcpy(rx + 4, "IPCRTR", sizeof "IPCRTR");
	d[3] = 24;
	assert(cell_mpss_edge_poll(&edge, 1) == CELL_MPSS_DOWN && d[2] == 24 && d[1] == 32);
	d[0] = d[1];
	rx[6] = QCOM_GLINK_OPEN_ACK | (uint32_t)edge.client.channel->lcid << 16;
	rx[8] = QCOM_GLINK_INTENT | 7u << 16;
	rx[9] = 1;
	rx[10] = 128;
	rx[11] = 2;
	d[3] = 48;
	assert(cell_mpss_edge_poll(&edge, 1) == CELL_MPSS_READY && pumps == 1);
	assert(d[2] == 48 && d[3] == 48 && d[0] == 32 && d[1] == 264);
	for (unsigned i = 0; i < 10; i++) {
		assert((tx[8 + 4 * i] & 0xffff) == QCOM_GLINK_INTENT);
		assert(tx[10 + 4 * i] == (i < 5 ? 0x800u : i < 8 ? 0x2000u : 0x4400u));
	}
	assert((tx[48] & 0xffff) == QCOM_GLINK_TX_DATA && tx[53] == QCOM_QRTR_HELLO);
	assert(cell_mpss_edge_poll(&edge, 0) == CELL_MPSS_ERROR && edge.client.channel);
	storage[sizeof storage - 1] = 1;
	generation++;
	assert(cell_mpss_edge_poll(&edge, 1) == CELL_MPSS_ERROR && !edge.client.channel);
	assert(!storage[sizeof storage - 1] && d[1] == 264 && pumps == 1);
	memset(d, 0, 32);
	p.generation = generation;
	assert(!cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage));
	cell_mpss_edge_close(&edge, 1);
	fail = 1;
	assert(cell_mpss_edge_poll(&edge, 2) == CELL_MPSS_ERROR && !edge.client.channel && d[1] == 8);

	static struct cell_runtime runtime;
	struct cell_wds_provider provider = { &edge, reject };
	fail = 0;
	memset(d, 0, 32);
	p.generation = ++generation;
	p.pump = NULL;
	struct cell_runtime_config c = { .platform = p, .route = r, .wda_port = 70,
		.wda_instance = 6, .voice_instance = 7, .request_timeout = 30,
		.data = { .provider = &provider, .target = { 4,1,9,CELL_MAP_IPV4 },
			.rx = { 4096,1,CELL_MAP_ALIGN4 }, .tx = { 4096,1,CELL_MAP_ALIGN4 },
			.timeout = 60, .reconnect = 1, .configure = configure, .revoke = revoke },
		.consumer = { .owner = &edge, .changed = change } };
	assert(!cell_runtime_open(&runtime, &c, storage, sizeof storage));
	assert(cell_runtime_poll(&runtime, 3, 0) == CELL_MPSS_DOWN);
	assert(cell_runtime_delay(&runtime, 0) == UINT64_MAX);
	d[0] = d[1];
	d[3] = 24;
	assert(cell_runtime_poll(&runtime, 3, 1) == CELL_MPSS_DOWN);
	d[0] = d[1];
	rx[6] = QCOM_GLINK_OPEN_ACK | (uint32_t)runtime.edge.client.channel->lcid << 16;
	d[3] = 48;
	assert(cell_runtime_poll(&runtime, 3, 2) == CELL_MPSS_READY);
	assert(runtime.pumped && runtime.wda.link && runtime.service.link == runtime.wda.link);
	assert(!cell_uplink_connect(&runtime.data, 2) && cell_runtime_delay(&runtime, 4) == 58);
	cell_runtime_sleep(&runtime, 2);
	assert(!runtime.paused);
	cell_runtime_sleep(&runtime, 3);
	assert(runtime.paused && runtime.service.suspended);
	assert(!cell_runtime_wake(&runtime, 3, 7));
	assert(cell_runtime_poll(&runtime, 3, 67) == CELL_MPSS_READY);
	assert(runtime.data.phase == CELL_LINK_FAILED);
	runtime.data.generation = 13;
	cell_runtime_close(&runtime, 3);
	assert(runtime.edge.client.map_generation == 13);
	assert(!runtime.platform.owner && !runtime.service.link && !runtime.wda.link);
	assert(cell_runtime_open(&runtime, &c, storage, sizeof storage) < 0);
}
