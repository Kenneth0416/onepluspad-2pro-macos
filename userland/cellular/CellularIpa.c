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
	if (!p || !range((uintptr_t)cpu, bytes))
		return 0;
	for (unsigned k = 0; k < 2; k++) {
		const struct cell_gsi_queue *q = k ? &p->tx : &p->rx;
		if (!range((uintptr_t)q->descriptors, q->ring_bytes) ||
		    !range((uintptr_t)q->packets, q->pool_bytes) ||
		    overlaps((uintptr_t)q->descriptors, q->ring_bytes, (uintptr_t)cpu, bytes) ||
		    overlaps((uintptr_t)q->packets, q->pool_bytes, (uintptr_t)cpu, bytes))
			return 0;
	}
	return 1;
}

static int distinct(const struct cell_ipa_provider *p, const struct cell_ipa *ipa)
{
	const struct cell_gsi_queue *a = &p->tx, *b = &p->rx;
	const uintptr_t cpu[] = { (uintptr_t)a->descriptors, (uintptr_t)a->packets,
				  (uintptr_t)b->descriptors, (uintptr_t)b->packets };
	const uint64_t device[] = { a->ring_iova, a->pool_iova, b->ring_iova, b->pool_iova };
	const size_t size[] = { a->ring_bytes, a->pool_bytes, b->ring_bytes, b->pool_bytes };
	for (unsigned i = 0; i < 4; i++) {
		if (overlaps(cpu[i], size[i], (uintptr_t)ipa, sizeof *ipa))
			return 0;
		for (unsigned j = 0; j < i; j++)
			if (overlaps(cpu[i], size[i], cpu[j], size[j]) ||
			    overlaps(device[i], size[i], device[j], size[j]))
				return 0;
	}
	return 1;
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
	if (i->hw.leased(i->hw.owner, gen) == 1 &&
	    !i->hw.publish(i->hw.owner, gen, q->channel, (uint32_t)(q->ring_iova + slot * CELL_GSI_ELEMENT)))
		return 0;
	cell_ipa_stop(i, gen);
	return -1;
}

int cell_ipa_bind(struct cell_ipa *i, struct cell_link *link, const struct cell_ipa_provider *p,
		  void *consumer, cell_ipa_input_fn input)
{
	if (!i || i->running || !link || !p || !p->owner || p->generation <= i->hw.generation ||
	    !consumer || !input || !p->leased || !p->publish || !p->stop || !p->event_type ||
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
	    !cell_ipa_separate(p, p, sizeof *p) || p->leased(p->owner, p->generation) != 1)
		return -1;
	*i = (struct cell_ipa){ .hw = *p, .link = link, .consumer = consumer, .input = input, .running = 1 };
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

enum cell_ipa_result cell_ipa_complete(struct cell_ipa *i, uint64_t gen, const uint8_t event[CELL_GSI_ELEMENT])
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
