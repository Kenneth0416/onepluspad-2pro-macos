/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularInbox.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Fictional NANPA range, synthetic GSM and UCS-2 frames. */
#define NUMBER 11, 0x91, 0x21, 0x20, 0x55, 0x05, 0x21, 0xf3
#define DATE 0x52, 0x10, 0x10, 0, 0, 0, 0
struct fixture {
	struct cell_wms session;
	struct cell_inbox box;
	struct cell_inbox_group groups[4];
	struct cell_sms_tpdu parts[8];
	uint16_t scratch[320];
	uint64_t time;
	const uint16_t *expect;
	size_t units;
	unsigned calls, complete, decline, disconnect;
	uint16_t tx;
};

static uint64_t tick(void *owner)
{
	return ((struct fixture *)owner)->time;
}

static int accept_message(void *owner, const struct cell_wms_event *e, const uint16_t *text, size_t units)
{
	struct fixture *f = owner;
	assert(e->kind == CELL_WMS_DELIVER);
	f->calls++;
	if (units) {
		assert(text && units == f->units && !memcmp(text, f->expect, units * sizeof *text));
		f->complete++;
	} else {
		assert(!text);
	}
	if (f->disconnect)
		cell_inbox_reset(&f->box);
	return f->decline ? 0 : 1;
}

static void open_box(struct fixture *f, size_t groups, size_t slots, size_t units)
{
	struct cell_inbox_config c = {
		.session = &f->session, .groups = f->groups, .capacity = groups,
		.parts = f->parts, .slots = slots, .text = f->scratch, .units = units,
		.lifetime = 12, .now = tick, .accept = accept_message, .context = f
	};
	assert(cell_inbox_init(&f->box, &c));
	assert(!cell_inbox_init(&f->box, &c));
}

static int empty(const void *data, size_t size)
{
	const uint8_t *p = data;
	while (size--)
		if (*p++)
			return 0;
	return 1;
}

static struct cell_sms_tpdu part(unsigned ref, unsigned pos, uint16_t unit)
{
	return (struct cell_sms_tpdu){ 28, { 0x44, NUMBER, 0, 8, DATE, 9, 6, 8, 4,
		ref >> 8, ref & 255, 2, pos, unit >> 8, unit & 255 } };
}

static void event(struct fixture *f, const struct cell_sms_tpdu *p, struct cell_wms_event *e)
{
	uint8_t body[11 + sizeof p->data] = { 0x11, p->length + 8, 0, 0, ++f->tx, 0, 0, 0, 6, p->length, 0 };
	memcpy(body + 11, p->data, p->length);
	assert(cell_wms_receive(&f->session, 1, body, p->length + 11, e) == CELL_WMS_DELIVER);
}

static int feed(struct fixture *f, struct cell_sms_tpdu p)
{
	struct cell_wms_event e;
	struct cell_wms_request r;
	const uint8_t ok[] = { 2, 4, 0, 0, 0, 0, 0 };
	event(f, &p, &e);
	int accepted = cell_inbox_incoming(&f->box, &e);
	assert(empty(f->scratch, sizeof f->scratch));
	assert(cell_wms_ack(&f->session, &e, accepted, f->tx, &r) == accepted);
	if (accepted)
		assert(cell_wms_reply(&f->session, f->tx, CELL_WMS_ACK, ok, sizeof ok) == CELL_WMS_ACCEPTED);
	return accepted;
}

static void interleave(void)
{
	struct fixture f = { .expect = u"星河", .units = 2 };
	open_box(&f, 4, 8, 320);
	struct cell_sms_tpdu a = part(1, 2, 0x6cb3), b = a, c = part(2, 1, 0x661f);
	b.data[8] = 0xf4;
	assert(feed(&f, a) && feed(&f, b) && feed(&f, c));
	assert(f.box.count == 3 && f.box.reserved == 6 && f.calls == 3);
	assert(feed(&f, a) && f.calls == 3);
	assert(!feed(&f, part(1, 2, 0x661f)) && f.calls == 3);
	/* A valid GSM part cannot join an existing UCS-2 group. */
	a.data[10] = 0;
	a.data[18] = 10;
	a.data[26] = 0x41;
	a.data[27] = 0x21;
	assert(!feed(&f, a) && f.box.count == 3 && f.calls == 3);
	a = part(1, 2, 0x6cb3);
	a.data[24] = 3;
	assert(!feed(&f, a) && f.box.count == 3 && f.calls == 3);
	f.decline = 1;
	assert(!feed(&f, part(1, 1, 0x661f)) && f.groups[0].used == 1 && f.complete == 1);
	assert(empty(f.parts + 1, sizeof f.parts[1]));
	f.decline = 0;
	assert(feed(&f, part(1, 1, 0x661f)) && f.complete == 2);
	assert(feed(&f, part(1, 1, 0x661f)) && f.complete == 2);
	b = part(1, 1, 0x661f);
	b.data[8] = 0xf4;
	assert(feed(&f, b) && feed(&f, part(2, 2, 0x6cb3)) && f.complete == 4);
	cell_inbox_reset(&f.box);
	assert(empty(f.parts, sizeof f.parts) && empty(f.groups, sizeof f.groups) && empty(&f.box, sizeof f.box));
}

static void admission(void)
{
	struct fixture f = { .expect = u"星河", .units = 2 };
	open_box(&f, 2, 4, 320);
	f.decline = 1;
	assert(!feed(&f, part(1, 1, 0x661f)) && !f.box.count && !f.box.reserved);
	f.decline = 0;
	assert(feed(&f, part(1, 1, 0x661f)));
	f.time = 4;
	assert(feed(&f, part(2, 1, 0x661f)));
	assert(!feed(&f, part(3, 1, 0x661f)));
	f.time = 11;
	assert(feed(&f, part(1, 1, 0x661f)) && !cell_inbox_expire(&f.box));
	f.time = 12;
	assert(cell_inbox_expire(&f.box) == 1 && f.box.count == 1 && f.groups[0].first == 0);
	assert(feed(&f, part(2, 2, 0x6cb3)) && f.complete == 1);
	assert(feed(&f, part(3, 1, 0x661f)) && feed(&f, part(4, 2, 0x6cb3)));
	assert(feed(&f, part(3, 2, 0x6cb3)) && f.complete == 2);
	f.time = 2;
	assert(!feed(&f, part(4, 1, 0x661f)) && !f.box.count && empty(f.parts, sizeof f.parts));
	f.disconnect = 1;
	assert(!feed(&f, part(5, 1, 0x661f)) && empty(&f.box, sizeof f.box) && empty(f.parts, sizeof f.parts));
}

static void bounds(void)
{
	struct fixture f = { 0 }, other = { 0 };
	struct cell_wms_event e;
	struct cell_sms_tpdu a = part(1, 1, 0x661f);
	open_box(&f, 1, 2, 2);
	event(&other, &a, &e);
	assert(!cell_inbox_incoming(&f.box, &e));
	event(&f, &a, &e);
	e.sequence = 2;
	assert(!cell_inbox_incoming(&f.box, &e) && !f.calls);
	e.sequence = 1;
	struct cell_wms_event stale = e;
	event(&f, &a, &e);
	assert(!cell_inbox_incoming(&f.box, &stale));
	assert(cell_inbox_incoming(&f.box, &e));
	struct cell_sms_tpdu b = { 30, { 0x44, NUMBER, 0, 8, DATE, 11, 6, 8, 4, 0, 1, 2, 2, 0x66, 0x1f, 0x6c, 0xb3 } };
	assert(!feed(&f, b) && f.calls == 1 && f.groups[0].used == 1);
	cell_inbox_reset(&f.box);
}

static void standalone(void)
{
	struct fixture f = { .expect = u"星", .units = 1 };
	const uint8_t d[] = { 0x11, 29, 0, 1, 7, 0, 0, 0, 6, 21, 0, 4, NUMBER, 0, 8, DATE, 2, 0x66, 0x1f };
	struct cell_wms_event e;
	open_box(&f, 3, 3, 2);
	assert(cell_wms_receive(&f.session, 1, d, sizeof d, &e) == CELL_WMS_DELIVER && !e.ack_required);
	assert(cell_inbox_incoming(&f.box, &e) && !f.session.ack_pending && f.calls == 1);
	assert(cell_inbox_incoming(&f.box, &e) && f.calls == 1);
	e.part.data[11]++; /* A different SMSC timestamp marks a distinct delivery. */
	assert(cell_inbox_incoming(&f.box, &e) && f.calls == 2);
	e.kind = CELL_WMS_STORED;
	assert(!cell_inbox_incoming(&f.box, &e) && f.calls == 2);
	f.time = 12;
	assert(cell_inbox_expire(&f.box) == 2 && empty(f.parts, sizeof f.parts));
	cell_inbox_reset(&f.box);
}

static void boundaries(void)
{
	const struct cell_sms_target target = { "+12025550123", 12, 19, 6 };
	const size_t lengths[] = { 70, 71, 134, 160, 161, 306, 307 };
	for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
		struct cell_sms_tpdu p[3];
		uint16_t text[307];
		struct fixture f = { .expect = text, .units = lengths[i] };
		open_box(&f, 2, 5, 320);
		for (size_t j = 0; j < f.units; j++)
			text[j] = i < 3 ? 0x661f : 'A';
		if (f.units == 161)
			text[152] = '^';
		size_t n = cell_sms_encode(&target, text, f.units, p, 3);
		assert(n == (i == 0 || i == 3 ? 1u : i == 6 ? 3u : 2u));
		for (size_t j = n; j-- > 0;) {
			/* Replace DA/MR with OA and the synthetic SMSC timestamp. */
			memmove(p[j].data + 1, p[j].data + 2, 10);
			memmove(p[j].data + 18, p[j].data + 12, p[j].length - 12);
			memcpy(p[j].data + 11, (uint8_t[]){ DATE }, 7);
			p[j].data[0] = n == 1 ? 4 : 0x44;
			p[j].length += 6;
			assert(feed(&f, p[j]));
		}
		assert(f.calls == n && f.complete == 1);
		cell_inbox_reset(&f.box);
	}
}

int main(void)
{
	interleave();
	admission();
	bounds();
	standalone();
	boundaries();
	puts("cellular: SMS inbox admission, reassembly, expiry and acceptance passed");
}
