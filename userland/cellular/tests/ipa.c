/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularIpa.h"
#include <assert.h>
#include <string.h>

/* In-memory coherent ring fixtures. Address values are opaque test labels. */
_Alignas(64) static uint8_t tx[64], rx[64];
static uint8_t out[4][4096], in[4][9216];
static struct cell_ipa ipa;
static struct cell_link *client;
static uint64_t epoch;
static unsigned received, stopped, tx_wp, rx_wp;

static int leased(void *owner, uint64_t generation)
{
	return owner == client && generation == epoch;
}

static int publish(void *owner, uint64_t generation, uint8_t channel, uint32_t wp)
{
	assert(leased(owner, generation));
	assert((channel == 3 || channel == 4) && !(wp & 15));
	if (channel == 3)
		tx_wp = wp;
	else
		rx_wp = wp;
	return 0;
}

static void stop(void *owner, uint64_t generation)
{
	assert(owner == client && generation == epoch);
	stopped++;
}

static int consume(void *owner, uint64_t generation, const uint8_t *data, size_t n)
{
	struct cell_ip_packet packet[4];
	assert(leased(owner, generation));
	assert(cell_map_decode(client, epoch, data, n, packet, 4) == 2);
	assert(packet[0].length == 20 && packet[1].length == 20);
	received++;
	return 0;
}

_Alignas(64) static uint8_t events[64];
static uint64_t rp, credit_wp;
static unsigned primes, credits;

static int read_rp(void *owner, uint64_t gen, uint8_t id, uint64_t *value)
{
	assert(owner == client && gen == epoch && id == 7);
	*value = rp;
	return 0;
}

static int credit(void *owner, uint64_t gen, uint8_t id, uint64_t wp, int prime)
{
	assert(owner == client && gen == epoch && id == 7);
	if (prime) {
		assert(wp == 0x3030);
		primes++;
	} else {
		assert(wp == 0x3000 + 16 * (credits % 4));
		credits++;
	}
	credit_wp = wp;
	return 0;
}

/* The APPS register bank is ordinary test memory, never a physical map. */
static uint32_t ee0[0x11000 / 4];
static void context(unsigned offset, uint32_t flags, uint32_t size, uint64_t iova)
{
	uint32_t *r = ee0 + offset / 4;
	r[0] = flags;
	r[1] = size;
	r[2] = r[4] = r[6] = (uint32_t)iova;
	r[3] = r[5] = r[7] = (uint32_t)(iova >> 32);
}

void exercise_ipa(struct cell_link *link, uint64_t generation)
{
	struct cell_ipa_provider hw = {
		.owner = link, .generation = generation, .endpoint = { 4, 5 }, .mux_id = 9,
		.tx = { tx, out[0], 0x1000, 0x10000, sizeof tx, sizeof out, sizeof out[0], 3 },
		.rx = { rx, in[0], 0x2000, 0x20000, sizeof rx, sizeof in, sizeof in[0], 4 },
		.layout = CELL_IPA_STATUS_5_5, .event_type = 0x22, .destination = 5, .alignment = 4,
		.leased = leased, .publish = publish, .stop = stop
	};
	epoch = generation;
	client = link;
	uint8_t ip[20] = { 0x45,0,0,20 };
	struct cell_ip_packet packet = { ip, 20 };
	uint8_t map[32];
	size_t n = cell_map_encode(link, epoch, &packet, 1, map, sizeof map);
	assert(n == 24);
	assert(!cell_ipa_separate(&hw, tx + 63, 1));
	assert(!cell_ipa_separate(&hw, in[3] + 9215, 1));
	assert(cell_ipa_separate(&hw, map, n));
	hw.rx.pool_iova = hw.tx.pool_iova;
	assert(cell_ipa_bind(&ipa, link, &hw, link, consume) < 0 && !rx_wp);
	hw.rx.pool_iova = 0x20000;
	assert(!cell_ipa_bind(&ipa, link, &hw, link, consume));
	assert(rx_wp == 0x2030 && rx[2] == 2 && rx[9] == 36 && rx[13] == 3 && rx[14] == 2);
	assert(cell_ipa_tx_available(&ipa, epoch) && !cell_ipa_tx_available(&ipa, 0));
	assert(cell_ipa_submit(&ipa, 0, map, n) == CELL_IPA_OBSOLETE);
	assert(cell_ipa_submit(&ipa, epoch, map, n - 1) == CELL_IPA_DROPPED && !tx_wp);
	for (unsigned k = 0; k < 3; k++)
		assert(cell_ipa_submit(&ipa, epoch, map, n) == CELL_IPA_OK && !memcmp(out[k], map, n));
	assert(cell_ipa_submit(&ipa, epoch, map, n) == CELL_IPA_FULL);
	assert(!cell_ipa_tx_available(&ipa, epoch));
	assert(tx_wp == 0x1030 && tx[2] == 1 && tx[8] == n && tx[13] == 2 && tx[14] == 2);
	uint8_t evt[16] = { [1] = 0x10,[11] = 2,[14] = 0x22,[15] = 3 };
	assert(cell_ipa_complete(&ipa, epoch, evt) == CELL_IPA_OK);
	assert(cell_ipa_tx_available(&ipa, epoch));
	assert(cell_ipa_submit(&ipa, epoch, map, n) == CELL_IPA_OK && tx_wp == 0x1000);
	evt[1] = 0x20;
	evt[15] = 4;
	evt[8] = 112;
	for (unsigned k = 0; k < 2; k++) {
		uint8_t *s = in[0] + 56 * k;
		s[0] = 1;
		s[4] = n;
		s[30] = 5;
		memcpy(s + 32, map, n);
	}
	memcpy(in[1], in[0], 112);
	in[1][56 + 30] = 9;
	assert(cell_ipa_complete(&ipa, epoch, evt) == CELL_IPA_OK && received == 1 && rx_wp == 0x2000);
	evt[0] = 16;
	assert(cell_ipa_complete(&ipa, epoch, evt) == CELL_IPA_DROPPED && received == 1);
	evt[0] = 32;
	evt[11] = 4;
	assert(cell_ipa_complete(&ipa, epoch, evt) == CELL_IPA_DROPPED && rx_wp == 0x2020);
	assert(cell_ipa_complete(&ipa, epoch, evt) == CELL_IPA_ERROR);
	assert(stopped == 1 && !ipa.running && cell_ipa_bind(&ipa, link, &hw, link, consume) < 0);
	/* A second provider owns coherent event credits. Check wrap, fairness
	 * budgets, stale IRQs, overlapping mappings and invalid producer RP. */
	struct cell_ipa polled = { 0 };
	hw.event_count = 1;
	hw.read_rp = read_rp;
	hw.credit = credit;
	hw.events[0] = (struct cell_gsi_events){ events, 0x1000, sizeof events, 7 };
	assert(cell_ipa_bind(&polled, link, &hw, link, consume) < 0 && !primes);
	hw.events[0].iova = rp = 0x3000;
	assert(!cell_ipa_bind(&polled, link, &hw, link, consume) && primes == 1);
	unsigned done = 1;
	assert(cell_ipa_poll(&polled, epoch + 1, 1, &done) == CELL_IPA_OBSOLETE && !done);
	assert(cell_ipa_poll(&polled, epoch, 2, &done) == CELL_IPA_OK && !done);
	assert(cell_ipa_complete(&polled, epoch, evt) == CELL_IPA_OBSOLETE);
	for (unsigned n = 0; n < 5; n++) {
		unsigned offset = n % 4 * CELL_GSI_ELEMENT;
		evt[0] = (uint8_t)offset;
		memcpy(events + offset, evt, sizeof evt);
		rp = 0x3000 + (n + 1) % 4 * CELL_GSI_ELEMENT;
		assert(cell_ipa_poll(&polled, epoch, 1, &done) == CELL_IPA_OK && done == 1);
		assert(credits == n + 1 && credit_wp == 0x3000 + offset);
	}
	rp++;
	assert(cell_ipa_poll(&polled, epoch, 2, &done) == CELL_IPA_ERROR && !done);
	assert(stopped == 2 && !polled.running && credits == 5);

	struct cell_ipa direct = { 0 };
	hw.tx.ring_iova |= UINT64_C(1) << 32;
	hw.rx.ring_iova |= UINT64_C(2) << 32;
	hw.events[0].iova |= UINT64_C(3) << 32;
	context(0x180, 0x10203082, 0x07000040, hw.tx.ring_iova);
	context(0x200, 0x10204002, 0x07000040, hw.rx.ring_iova);
	context(0x8380, 0x10100782, 64, hw.events[0].iova);
	uint32_t *tdb = ee0 + 0x10018 / 4, *rdb = ee0 + 0x10020 / 4, *edb = ee0 + 0x10838 / 4;
	hw.ee0 = ee0;
	hw.ee0_bytes = sizeof ee0;
	assert(cell_ipa_bind(&direct, link, &hw, link, consume) < 0); /* mixed accessors */
	hw.credit = NULL;
	hw.read_rp = NULL;
	hw.publish = NULL;
	hw.ee0_bytes--;
	assert(cell_ipa_bind(&direct, link, &hw, link, consume) < 0);
	hw.ee0_bytes++;
	ee0[0x184 / 4] ^= 1u << 24; /* different completion owner */
	assert(cell_ipa_bind(&direct, link, &hw, link, consume) < 0);
	ee0[0x184 / 4] ^= 1u << 24;
	ee0[0x8398 / 4] += 16; /* already primed */
	assert(cell_ipa_bind(&direct, link, &hw, link, consume) < 0);
	ee0[0x8398 / 4] -= 16;
	assert(!rdb[0] && !edb[0] && !tdb[0]);
	assert(!cell_ipa_bind(&direct, link, &hw, link, consume));
	assert(rdb[0] == 0x2030 && rdb[1] == 2 && edb[0] == 0x3030 && edb[1] == 3);
	assert(cell_ipa_submit(&direct, epoch, map, n) == CELL_IPA_OK);
	assert(tdb[0] == 0x1010 && tdb[1] == 1);
	events[1] = 0x10;
	events[4] = 1;
	events[11] = 2;
	events[14] = 0x22;
	events[15] = 3;
	ee0[0x8390 / 4] += 16;
	assert(cell_ipa_poll(&direct, epoch, 2, &done) == CELL_IPA_OK && done == 1);
	assert(edb[0] == 0x3000 && edb[1] == 3 && direct.tx.done == 1);
	ee0[0x8394 / 4]++;
	assert(cell_ipa_poll(&direct, epoch, 1, &done) == CELL_IPA_ERROR && !done && stopped == 3);
}
