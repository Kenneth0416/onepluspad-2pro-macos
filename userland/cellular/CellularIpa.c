/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularIpa.h"

/* OnePlusOSS SM8750 d50b305f, dataipa/drivers/platform/msm/gsi:
 * gsi.h:363-368,1571-1617 and gsi.c:631-650,695-719,797-814,4283-4323.
 * Only unchained GPI DATA descriptors. Never issue immediate commands. */
enum { GSI_DATA = 2, GSI_EOT = 2, GSI_EOB = 4, GSI_GCI = 0x28, STATUS = 32 };

static uint16_t le16(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

static uint64_t le64(const uint8_t *p)
{
	uint64_t v = 0;
	for (unsigned i = 0; i < 8; i++)
		v |= (uint64_t)p[i] << (8 * i);
	return v;
}

static int range(uint64_t start, size_t n)
{
	return start && n && n - 1 <= UINT64_MAX - start;
}

static int overlaps(uint64_t a, size_t n, uint64_t b, size_t m)
{
	return a < b ? b - a < n : a - b < m;
}

static int valid(const struct cell_gsi_queue *q, size_t minimum)
{
	size_t n = q->ring_bytes;
	if (n < 2 * CELL_GSI_ELEMENT || n > UINT16_MAX || (n & (n - 1)) ||
	    !q->stride || q->stride < minimum || q->pool_bytes / q->stride < n / CELL_GSI_ELEMENT ||
	    (q->ring_iova & (n - 1)) || (uintptr_t)q->descriptors % CELL_GSI_ELEMENT)
		return 0;
	return range((uintptr_t)q->descriptors, n) && range((uintptr_t)q->packets, q->pool_bytes) &&
	       range(q->ring_iova, n) && range(q->pool_iova, q->pool_bytes);
}

int cell_ipa_separate(const struct cell_ipa_provider *p, const void *cpu, size_t bytes)
{
	if (!p || p->event_count > 2 || !range((uintptr_t)cpu, bytes))
		return 0;
	for (unsigned k = 0; k < 2; k++) {
		const struct cell_gsi_queue *q = k ? &p->tx : &p->rx;
		if (!range((uintptr_t)q->descriptors, q->ring_bytes) ||
		    !range((uintptr_t)q->packets, q->pool_bytes) ||
		    overlaps((uintptr_t)q->descriptors, q->ring_bytes, (uintptr_t)cpu, bytes) ||
		    overlaps((uintptr_t)q->packets, q->pool_bytes, (uintptr_t)cpu, bytes))
			return 0;
	}
	for (unsigned k = 0; k < p->event_count; k++) {
		const struct cell_gsi_events *e = p->events + k;
		if (!range((uintptr_t)e->records, e->bytes) ||
		    overlaps((uintptr_t)e->records, e->bytes, (uintptr_t)cpu, bytes))
			return 0;
	}
	return 1;
}

static int distinct(const struct cell_ipa_provider *p, const struct cell_ipa *ipa)
{
	const struct cell_gsi_queue *a = &p->tx, *b = &p->rx;
	uintptr_t cpu[6] = { (uintptr_t)a->descriptors, (uintptr_t)a->packets,
			     (uintptr_t)b->descriptors, (uintptr_t)b->packets };
	uint64_t device[6] = { a->ring_iova, a->pool_iova, b->ring_iova, b->pool_iova };
	size_t size[6] = { a->ring_bytes, a->pool_bytes, b->ring_bytes, b->pool_bytes };
	if (p->event_count > 2)
		return 0;
	for (unsigned k = 0; k < p->event_count; k++) {
		const struct cell_gsi_events *e = p->events + k;
		size_t bytes = e->bytes;
		if (bytes < 2 * CELL_GSI_ELEMENT || bytes > UINT16_MAX || (bytes & (bytes - 1)) ||
		    (e->iova & (bytes - 1)) || (uintptr_t)e->records % CELL_GSI_ELEMENT ||
		    !range((uintptr_t)e->records, bytes) || !range(e->iova, bytes) ||
		    (k && e->id == p->events[0].id))
			return 0;
		cpu[4+k] = (uintptr_t)e->records;
		device[4+k] = e->iova;
		size[4+k] = bytes;
	}
	for (unsigned i = 0; i < 4u + p->event_count; i++) {
		if (overlaps(cpu[i], size[i], (uintptr_t)ipa, sizeof *ipa))
			return 0;
		for (unsigned j = 0; j < i; j++)
			if (overlaps(cpu[i], size[i], cpu[j], size[j]) ||
			    overlaps(device[i], size[i], device[j], size[j]))
				return 0;
	}
	return 1;
}

/* SM8750 APPS EE0, GSI 5.5. Register layout from the public OnePlusOSS
 * d50b305f dataipa hardware definitions (ipa_v3/ipa.c:7768,
 * gsi/gsihal/gsihal_reg.c:1720-1888,2455 and gsihal_reg_i.h).
 * ee0 starts at the first AP channel context (gsi-base + 0x14000).
 * No global registers, channel commands or context writes here. */
enum { EV_CTX = 0x8000, CH_DB = 0x10000, EV_DB = 0x10800, EE_BYTES = 0x11000 };

static uint64_t pair(volatile uint32_t *reg)
{
	uint32_t low = reg[0];
	return (uint64_t)reg[1] << 32 | low;
}

static int gsi55_fresh(const struct cell_ipa_provider *p, const struct cell_ipa *i)
{
	volatile uint32_t *base = p->ee0;
	uintptr_t start = (uintptr_t)base;
	if (!base)
		return !p->ee0_bytes && p->publish && (!p->event_count || (p->credit && p->read_rp));
	if (start % 4 || p->ee0_bytes < EE_BYTES || !p->event_count ||
	    p->publish || p->credit || p->read_rp || !range(start, p->ee0_bytes) ||
	    overlaps(start, p->ee0_bytes, (uintptr_t)i, sizeof *i) ||
	    overlaps(start, p->ee0_bytes, (uintptr_t)p, sizeof *p) ||
	    !cell_ipa_separate(p, (const void *)base, p->ee0_bytes))
		return 0;

	/* Check both GPI channels and their assigned event rings before
	 * returning even one credit. The platform has already powered and
	 * started the pair and must exclude concurrent owners until stop. */
	for (unsigned k = 0; k < 2; k++) {
		const struct cell_gsi_queue *q = k ? &p->rx : &p->tx;
		const struct cell_gsi_events *e = &p->events[k && p->event_count == 2];
		volatile uint32_t *r = base + q->channel * (0x80 / 4);
		uint32_t identity = (CELL_GSI_ELEMENT << 24) | (2u << 20) |
				    ((uint32_t)q->channel << 12) | (k ? 0 : 0x80) | 2u;
		if (r[0] != identity || r[1] != ((uint32_t)e->id << 24 | (uint32_t)q->ring_bytes) ||
		    pair(r + 2) != q->ring_iova || pair(r + 4) != q->ring_iova || pair(r + 6) != q->ring_iova)
			return 0;
	}
	for (unsigned k = 0; k < p->event_count; k++) {
		const struct cell_gsi_events *e = &p->events[k];
		volatile uint32_t *r = base + EV_CTX / 4 + e->id * (0x80 / 4);
		uint32_t identity = (CELL_GSI_ELEMENT << 24) | (1u << 20) | (uint32_t)e->id << 8 | 2u;
		/* MSI or line interrupts are both valid, but only for APPS EE0. */
		if ((r[0] & ~0x80u) != identity || (r[1] & 0xffffffu) != e->bytes ||
		    pair(r + 2) != e->iova || pair(r + 4) != e->iova || pair(r + 6) != e->iova)
			return 0;
	}
	return 1;
}

static int read_event_pointer(const struct cell_ipa_provider *p, const struct cell_gsi_events *e, uint64_t *rp)
{
	if (!p->ee0)
		return p->read_rp(p->owner, p->generation, e->id, rp);
	/* The aligned ring cannot cross a 4 GiB boundary. Reject a changed
	 * high word instead of accepting an RP from a new context. */
	volatile uint32_t *reg = p->ee0 + EV_CTX / 4 + e->id * (0x80 / 4) + 4;
	*rp = pair(reg);
	return (*rp >> 32) != (e->iova >> 32);
}

static void doorbell(volatile uint32_t *base, unsigned bank, uint8_t id, uint64_t wp, int prime)
{
	volatile uint32_t *reg = base + bank / 4 + 2u * id;
	if (prime) {
		reg[1] = (uint32_t)(wp >> 32);
#if defined(__aarch64__) && defined(KERNEL)
		__asm__ volatile("dmb oshst" ::: "memory");
#else
		__atomic_thread_fence(__ATOMIC_RELEASE);
#endif
	}
	reg[0] = (uint32_t)wp;
}

static unsigned advance(const struct cell_gsi_queue *q, unsigned slot)
{
	return (slot + 1) % (q->ring_bytes / CELL_GSI_ELEMENT);
}

int cell_ipa_tx_available(const struct cell_ipa *i, uint64_t generation)
{
	return i && i->running && i->hw.generation == generation &&
	       advance(&i->hw.tx, i->tx.next) != i->tx.done;
}

static void post(const struct cell_gsi_queue *q, struct cell_gsi_cursor *c, unsigned length, int rx)
{
	uint64_t addr = q->pool_iova + (uint64_t)c->next * q->stride;
	uint8_t *tre = q->descriptors + c->next * CELL_GSI_ELEMENT;
	for (unsigned i = 0; i < 8; i++)
		tre[i] = (uint8_t)(addr >> (8 * i));
	tre[8] = (uint8_t)length;
	tre[9] = (uint8_t)(length >> 8);
	tre[10] = tre[11] = tre[12] = tre[15] = 0;
	/* ipa_v3/ipa_dp.c:780-789,3106-3107. One EOT per transfer.
	 * No interrupt suppression, and request EOB for receive buffers. */
	tre[13] = rx ? 3 : 2;
	tre[14] = GSI_DATA;
	c->next = advance(q, c->next);
}

void cell_ipa_stop(struct cell_ipa *i, uint64_t generation)
{
	if (!i || !i->running || i->hw.generation != generation)
		return;
	i->running = 0;
	i->hw.stop(i->hw.owner, generation);
	*i = (struct cell_ipa){ .hw.generation = generation };
}

static int publish(struct cell_ipa *i, const struct cell_gsi_queue *q, unsigned slot)
{
	uint64_t gen = i->hw.generation;
#if defined(__aarch64__) && defined(KERNEL)
	__asm__ volatile("dmb oshst" ::: "memory");
#else
	__atomic_thread_fence(__ATOMIC_RELEASE);
#endif
	if (i->hw.leased(i->hw.owner, gen) == 1) {
		uint64_t wp = q->ring_iova + slot * CELL_GSI_ELEMENT;
		if (i->hw.ee0) {
			doorbell(i->hw.ee0, CH_DB, q->channel, wp, 1);
			return 0;
		}
		if (!i->hw.publish(i->hw.owner, gen, q->channel, (uint32_t)wp))
			return 0;
	}
	cell_ipa_stop(i, gen);
	return -1;
}

/* OnePlusOSS d50b305f gsi.c:751-811 and 1994-2019. An initially
 * empty event ring has RP at base and grants all but one slot. */
static int grant_event(const struct cell_ipa_provider *p, unsigned k, size_t offset, int prime)
{
	const struct cell_gsi_events *e = p->events + k;
#if defined(__aarch64__) && defined(KERNEL)
	/* Finish reading the old event before the producer can overwrite it. */
	__asm__ volatile("dmb osh" ::: "memory");
#else
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
	if (p->leased(p->owner, p->generation) != 1)
		return -1;
	if (p->ee0) {
		doorbell(p->ee0, EV_DB, e->id, e->iova + offset, prime);
		return 0;
	}
	return p->credit(p->owner, p->generation, e->id, e->iova + offset, prime);
}

static int prime_events(const struct cell_ipa_provider *p)
{
	for (unsigned k = 0; k < p->event_count; k++) {
		const struct cell_gsi_events *e = p->events + k;
		uint64_t rp = 0;
		if (p->leased(p->owner, p->generation) != 1 ||
		    read_event_pointer(p, e, &rp) || rp != e->iova)
			return -1;
	}
	for (unsigned k = 0; k < p->event_count; k++) {
		const struct cell_gsi_events *e = p->events + k;
		__builtin_memset(e->records, 0, e->bytes);
		if (grant_event(p, k, e->bytes - CELL_GSI_ELEMENT, 1))
			return -1;
	}
	return 0;
}

int cell_ipa_bind(struct cell_ipa *i, struct cell_link *link, const struct cell_ipa_provider *p,
		  void *consumer, cell_ipa_input_fn input)
{
	if (!i || i->running || !link || !p || !p->owner || p->generation <= i->hw.generation ||
	    !consumer || !input || !p->leased || !p->stop || !p->event_type ||
	    p->event_type == GSI_GCI || p->tx.channel == p->rx.channel ||
	    !cell_map_active(link, p->generation) || !link->wda || !link->wda->bound ||
	    !cell_wda_matches_format(link->wda, link->map.format) || link->wda->link != link ||
	    link->wda->generation != p->generation || link->map.mux_id != p->mux_id ||
	    link->wda->endpoint.type != p->endpoint.type ||
	    link->wda->endpoint.interface_number != p->endpoint.interface_number)
		return -1;
	uint64_t needed = link->map.rx.bytes;
	if (p->layout == CELL_IPA_STATUS_5_5) {
		if (!p->alignment || (p->alignment & (p->alignment - 1)))
			return -1;
		needed += (uint64_t)link->map.rx.packets * (STATUS + p->alignment - 1);
	} else if (p->layout != CELL_IPA_RAW_MAP) {
		return -1;
	}
	if (needed > UINT16_MAX || !valid(&p->rx, (size_t)needed) || !valid(&p->tx, link->map.tx.bytes) ||
	    !distinct(p, i) || !cell_ipa_separate(p, link, sizeof *link) ||
	    !cell_ipa_separate(p, p, sizeof *p) || p->leased(p->owner, p->generation) != 1 ||
	    !gsi55_fresh(p, i))
		return -1;
	*i = (struct cell_ipa){ .hw = *p, .link = link, .consumer = consumer, .input = input, .running = 1 };
	if (prime_events(&i->hw)) {
		cell_ipa_stop(i, p->generation);
		return -1;
	}
	/* One unused slot distinguishes a full GPI queue from an empty one. */
	while (advance(&i->hw.rx, i->rx.next) != i->rx.done)
		post(&i->hw.rx, &i->rx, i->hw.rx.stride, 1);
	return publish(i, &i->hw.rx, i->rx.next);
}

static enum cell_ipa_result fault(struct cell_ipa *i)
{
	cell_ipa_stop(i, i->hw.generation);
	return CELL_IPA_ERROR;
}

enum cell_ipa_result cell_ipa_submit(struct cell_ipa *i, uint64_t gen, const uint8_t *map, size_t n)
{
	if (!i || !i->running || i->hw.generation != gen)
		return CELL_IPA_OBSOLETE;
	const struct cell_gsi_queue *q = &i->hw.tx;
	if (!cell_map_validate_tx(i->link, gen, map, n) || n > q->stride ||
	    overlaps((uintptr_t)q->packets, q->pool_bytes, (uintptr_t)map, n))
		return CELL_IPA_DROPPED;
	if (advance(q, i->tx.next) == i->tx.done)
		return CELL_IPA_FULL;
	if (i->hw.leased(i->hw.owner, gen) != 1)
		return fault(i);
	__builtin_memcpy(q->packets + i->tx.next * q->stride, map, n);
	post(q, &i->tx, (unsigned)n, 0);
	return publish(i, q, i->tx.next) ? CELL_IPA_ERROR : CELL_IPA_OK;
}

/* dataipa ipa_v3/ipahal/ipahal_i.h:1001-1037,1118-1124 and
 * ipahal.c:1601-1625,1682-1698. Linux v6.18 ipa_endpoint.c:1549-1580.
 * Compact only ordinary status-prefixed packets. Reject exceptions,
 * checksum trailers and split transfers before handing up any views. */
static size_t strip(const struct cell_ipa *ipa, uint8_t *data, size_t n)
{
	const struct cell_ipa_provider *p = &ipa->hw;
	size_t header = cell_map_header_size(ipa->link->map.format);
	if (p->layout == CELL_IPA_RAW_MAP)
		return n;
	size_t used = 0;
	for (size_t at = 0; at < n;) {
		if (n - at < STATUS)
			return 0;
		const uint8_t *s = data + at;
		unsigned length = le16(s + 4);
		at += STATUS;
		if (s[0] != 1 && s[0] != 0x40)
			return 0;
		if (!length)
			continue;
		size_t padded = (length + p->alignment - 1u) & ~(p->alignment - 1u);
		if (s[1] || (s[3] & 1) || s[30] != p->destination || padded > n - at ||
		    length < header || length != header + ((unsigned)data[at + 2] << 8) + data[at + 3])
			return 0;
		__builtin_memmove(data + used, data + at, length);
		used += length;
		at += padded;
	}
	return used;
}

static enum cell_ipa_result complete(struct cell_ipa *i, uint64_t gen, const uint8_t event[CELL_GSI_ELEMENT])
{
	if (!i || !i->running || i->hw.generation != gen || !event)
		return CELL_IPA_OBSOLETE;
	int rx = event[15] == i->hw.rx.channel;
	const struct cell_gsi_queue *q = rx ? &i->hw.rx : &i->hw.tx;
	struct cell_gsi_cursor *c = rx ? &i->rx : &i->tx;
	if (i->hw.leased(i->hw.owner, gen) != 1 || event[14] != i->hw.event_type ||
	    event[15] != q->channel || c->done == c->next ||
	    le64(event) != q->ring_iova + c->done * CELL_GSI_ELEMENT ||
	    (event[11] != GSI_EOT && (!rx || event[11] != GSI_EOB)))
		return fault(i);
#if defined(__aarch64__) && defined(KERNEL)
	__asm__ volatile("dmb oshld" ::: "memory");
#else
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
	unsigned slot = c->done;
	c->done = advance(q, slot);
	if (!rx)
		return CELL_IPA_OK;
	size_t n = le16(event + 8);
	if (n > q->stride)
		return fault(i);
	enum cell_ipa_result result = CELL_IPA_DROPPED;
	/* ipa_dp.c:5389-5400 discards WAN EOB. Replenish even on a drop. */
	if (event[11] == GSI_EOT && n && cell_map_active(i->link, gen)) {
		uint8_t *data = q->packets + slot * q->stride;
		size_t length = strip(i, data, n);
		if (length && length <= i->link->map.rx.bytes && !i->input(i->consumer, gen, data, length))
			result = CELL_IPA_OK;
	}
	if (!i->running || i->hw.generation != gen)
		return CELL_IPA_OBSOLETE;
	if (!i->link->map.exclusive || i->link->map.generation != gen ||
	    i->hw.leased(i->hw.owner, gen) != 1)
		return fault(i);
	post(q, c, q->stride, 1);
	return publish(i, q, c->next) ? CELL_IPA_ERROR : result;
}

enum cell_ipa_result cell_ipa_complete(struct cell_ipa *i, uint64_t gen, const uint8_t event[CELL_GSI_ELEMENT])
{
	if (!i || i->hw.event_count)
		return CELL_IPA_OBSOLETE;
	return complete(i, gen, event);
}

enum cell_ipa_result cell_ipa_poll(struct cell_ipa *i, uint64_t gen, unsigned budget, unsigned *consumed)
{
	if (!consumed)
		return CELL_IPA_ERROR;
	*consumed = 0;
	if (!i || !i->running || i->hw.generation != gen || !i->hw.event_count)
		return CELL_IPA_OBSOLETE;
	const struct cell_ipa_provider *p = &i->hw;
	unsigned empty = 0;
	while (*consumed < budget && empty < p->event_count) {
		unsigned k = i->next_ring;
		i->next_ring = (k + 1) % p->event_count;
		const struct cell_gsi_events *e = p->events + k;
		uint64_t rp = 0;
		if (p->leased(p->owner, gen) != 1 || read_event_pointer(p, e, &rp) ||
		    rp < e->iova || rp - e->iova >= e->bytes || rp % CELL_GSI_ELEMENT)
			return fault(i);
		size_t at = i->event_offset[k];
		if (e->iova + at == rp) {
			empty++;
			continue;
		}
		empty = 0;
#if defined(__aarch64__) && defined(KERNEL)
		__asm__ volatile("dmb oshld" ::: "memory");
#else
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
		uint8_t event[CELL_GSI_ELEMENT];
		__builtin_memcpy(event, e->records + at, sizeof event);
		if (p->event_count == 2 && event[15] != (k ? p->rx.channel : p->tx.channel))
			return fault(i);
		/* The last reserved slot moves to the consumed entry. Return the
		 * credit before complete() can post another RX channel descriptor. */
		if (grant_event(p, k, at, 0))
			return fault(i);
		i->event_offset[k] = (at + CELL_GSI_ELEMENT) % e->bytes;
		(*consumed)++;
		enum cell_ipa_result rc = complete(i, gen, event);
		if (rc == CELL_IPA_ERROR || rc == CELL_IPA_OBSOLETE)
			return rc;
	}
	return CELL_IPA_OK;
}
