/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularInbox.h"

static void wipe(void *data, size_t size)
{
	volatile uint8_t *p = data;
	while (size--)
		*p++ = 0;
}

static void clear_storage(const struct cell_inbox_config *c)
{
	wipe(c->parts, c->slots * sizeof *c->parts);
	wipe(c->groups, c->capacity * sizeof *c->groups);
	wipe(c->text, c->units * sizeof *c->text);
}

int cell_inbox_init(struct cell_inbox *b, const struct cell_inbox_config *c)
{
	if (!b || b->config.session || !c || !c->session || !c->now || !c->accept || !c->lifetime ||
	    !c->groups || !c->capacity || c->capacity > SIZE_MAX / sizeof *c->groups ||
	    !c->parts || !c->slots || c->slots > SIZE_MAX / sizeof *c->parts ||
	    !c->text || !c->units || c->units > SIZE_MAX / sizeof *c->text)
		return 0;
	*b = (struct cell_inbox){ .config = *c };
	clear_storage(&b->config);
	return 1;
}

void cell_inbox_reset(struct cell_inbox *b)
{
	if (!b || !b->config.session)
		return;
	if (b->busy) {
		b->closing = 1;
		return;
	}
	clear_storage(&b->config);
	wipe(b, sizeof *b);
}

/* An admitted message owns enough contiguous slots for every missing
 * segment. Compact the caller's shared pool without a second TPDU array. */
static void remove_groups(struct cell_inbox *b, size_t i, size_t number)
{
	struct cell_inbox_group *g = b->config.groups;
	struct cell_sms_tpdu *p = b->config.parts;
	size_t first = g[i].first;
	size_t end = i + number < b->count ? g[i + number].first : b->reserved;
	size_t count = end - first;

	b->reserved -= count;
	if (first < b->reserved)
		__builtin_memmove(p + first, p + first + count, (b->reserved - first) * sizeof *p);
	wipe(p + b->reserved, count * sizeof *p);
	for (b->count -= number; i < b->count; i++) {
		g[i] = g[i + number];
		g[i].first -= count;
	}
	wipe(g + b->count, number * sizeof *g);
}

/* Never extend the lifetime on duplicate or out-of-order arrivals. */
static size_t reap(struct cell_inbox *b, uint64_t now)
{
	size_t n = 0;
	while (n < b->count && (now < b->last || now - b->config.groups[n].started >= b->config.lifetime))
		n++;
	if (n)
		remove_groups(b, 0, n);
	b->last = now;
	return n;
}

size_t cell_inbox_expire(struct cell_inbox *b)
{
	if (!b || !b->config.session || b->busy)
		return 0;
	b->busy = 1;
	size_t expired = reap(b, b->config.now(b->config.context));
	b->busy = 0;
	if (b->closing)
		cell_inbox_reset(b);
	return expired;
}

/* Both TPDUs passed cell_sms_part. TS 23.040 §9.2.3.24.1/8: group by
 * numeric origin and 8/16-bit concat reference. Conflicting counts, DCS
 * or sequence payloads then fail cell_sms_collect, never start a new group.
 * A standalone DELIVER has no reference. Only an exact repeat matches it. */
static int matches(const struct cell_sms_tpdu *a, const struct cell_sms_tpdu *b)
{
	const uint8_t *p = a->data, *q = b->data;
	if (!(p[0] & 0x40) || !(q[0] & 0x40))
		return a->length == b->length && !__builtin_memcmp(p, q, a->length);
	unsigned address = 2 + (p[1] + 1) / 2;
	if (p[1] != q[1] || __builtin_memcmp(p + 1, q + 1, address))
		return 0;
	p += 11 + address;
	q += 11 + address;
	return p[0] == q[0] && !__builtin_memcmp(p + 3, q + 3, p[0] - 4);
}

static struct cell_inbox_group *reserve_group(struct cell_inbox *b, uint8_t count)
{
	const struct cell_inbox_config *c = &b->config;
	if (count > c->slots || count > c->units)
		return NULL;
	/* Only completed, already accepted messages are evictable. */
	size_t room = c->slots - b->reserved;
	for (size_t i = 0; i < b->count && room < count; i++)
		if (c->groups[i].used == c->groups[i].count)
			room += c->groups[i].count;
	if (room < count)
		return NULL;
	while (b->count == c->capacity || c->slots - b->reserved < count) {
		size_t i = 0;
		while (i < b->count && c->groups[i].used < c->groups[i].count)
			i++;
		if (i == b->count)
			return NULL;
		remove_groups(b, i, 1);
	}
	struct cell_inbox_group *g = &c->groups[b->count++];
	*g = (struct cell_inbox_group){ .started = b->last, .first = b->reserved, .count = count };
	b->reserved += count;
	return g;
}

static int store(struct cell_inbox *b, const struct cell_wms_event *e)
{
	const struct cell_inbox_config *c = &b->config;
	struct cell_inbox_group *g = NULL;
	uint8_t count, seq;
	if (!cell_sms_part(&e->part, &count, &seq) || count != e->count || seq != e->sequence)
		return 0;
	for (size_t i = 0; i < b->count; i++) {
		if (matches(c->parts + c->groups[i].first, &e->part)) {
			g = c->groups + i;
			break;
		}
	}
	if (!g)
		g = reserve_group(b, count);
	if (!g || g->count != count)
		return 0;

	struct cell_sms_tpdu *parts = c->parts + g->first;
	enum cell_sms_collect_result r = cell_sms_collect(parts, &g->used, count, &e->part);
	if (r == CELL_SMS_DUPLICATE)
		return 1; /* The exact segment was already accepted by this binding. */
	size_t units = 0;
	int accepted = 0;
	if (r == CELL_SMS_COMPLETE)
		units = cell_sms_decode(parts, count, c->text, c->units);
	if (r == CELL_SMS_PART || units)
		accepted = c->accept(c->context, e, units ? c->text : NULL, units) == 1;
	wipe(c->text, units * sizeof *c->text);
	if (!accepted) {
		if (r != CELL_SMS_REJECTED)
			wipe(parts + --g->used, sizeof *parts);
		if (!g->used)
			remove_groups(b, b->count - 1, 1);
	}
	return accepted;
}

int cell_inbox_incoming(void *owner, const struct cell_wms_event *e)
{
	struct cell_inbox *b = owner;
	if (!b || !b->config.session || b->busy || !e || e->kind != CELL_WMS_DELIVER)
		return 0;
	const struct cell_wms *session = b->config.session;
	if ((e->owner && e->owner != session) || (e->ack_required &&
	    (e->owner != session || !session->ack_pending || e->receipt != session->receipt ||
	     e->transaction_id != session->ack_id)))
		return 0;
	b->busy = 1;
	uint64_t now = b->config.now(b->config.context);
	int forward = now >= b->last;
	reap(b, now);
	int accepted = forward && !b->closing && store(b, e);
	b->busy = 0;
	if (b->closing) {
		cell_inbox_reset(b);
		return 0;
	}
	return accepted;
}
