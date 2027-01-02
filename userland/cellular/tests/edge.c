/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularMpssEdge.h"
#include <assert.h>
#include <string.h>

/* In-memory uncached SMEM records, with the RX item published after VERSION. */
_Alignas(8) static uint32_t mem[0xa000 / 4];
static uint8_t storage[CELL_MPSS_INTENT_BYTES];
static struct cell_mpss_edge edge;
static unsigned calls, pumps, fail;
static uint64_t generation = 1;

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
	uint32_t *d = item(478, 32), *tx = item(479, 16384);

	assert(cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage));
	toc[11] = part[1] = 1u << 16;
	p.remote_pid = 2;
	assert(cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage));
	p.remote_pid = 1;
	p.generation = 2;
	assert(cell_mpss_edge_open(&edge, &p, &r, storage, sizeof storage));
	p.generation = 1;
	d[1] = 8;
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
}
