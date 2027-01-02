/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularWms.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

/* Synthetic NANPA fiction-range PDUs. No device or transport. */
#define TARGET 11, 0x91, 0x21, 0x20, 0x55, 0x05, 0x21, 0xf3
#define DATE 0x52, 0x10, 0x10, 0, 0, 0, 0
#define EPOCH 1735689600ULL
#define OK 2, 4, 0, 0, 0, 0, 0
static const struct cell_status ready = {
	.source = { [CELL_UIM] = CELL_VALID, [CELL_NAS] = CELL_VALID, [CELL_WMS] = CELL_VALID },
	.sim = SIM_READY, .serving.registration = REG_REGISTERED, .sms_transport = SMS_FULL
};
static const struct cell_sms_target target = { "+12025550123", 12, 255, 42 };
static const struct cell_sms_tpdu report = { 25, { 6, 255, TARGET, DATE, DATE, 0 } };
static const uint8_t ok[] = { OK };
struct fixture {
	uint64_t now;
	struct cell_delivery_entry entries[4];
	struct cell_delivery_tracker tracker;
	struct cell_wms w;
	struct cell_sms_tpdu parts[2];
	struct cell_wms_request request;
	struct cell_wms_event event;
	struct cell_delivery_result result;
	uint16_t tx;
};

static uint64_t clock_now(void *context)
{
	return ((struct fixture *)context)->now;
}

static void init(struct fixture *f)
{
	*f = (struct fixture){ .now = EPOCH };
	f->tracker = (struct cell_delivery_tracker){
		.entries = f->entries, .capacity = 4, .lifetime = 60, .now = clock_now, .context = f
	};
}

static int begin(struct fixture *f, const struct cell_sms_target *t, unsigned units, uint64_t job)
{
	uint16_t text[71] = { 0 };
	for (unsigned i = 0; i < units; i++)
		text[i] = 0x661f;
	assert(cell_wms_begin(&f->w, &ready, t, text, units, f->parts, 2, 1) == (units > 70 ? 2u : 1u));
	return !job || cell_wms_request_reports(&f->w, &f->tracker, job);
}

static void next(struct fixture *f, uint8_t first, uint8_t mr)
{
	assert(cell_wms_next(&f->w, &ready, ++f->tx, &f->request));
	assert(f->request.body[6] == 0 && f->request.body[7] == first && f->request.body[8] == mr);
}

static enum cell_wms_result reply(struct fixture *f, unsigned id)
{
	uint8_t response[] = { OK, 1, 2, 0, id & 255, id >> 8 };
	return cell_wms_reply(&f->w, f->tx, CELL_WMS_SEND, response, id == UINT_MAX ? 7 : sizeof response);
}

static int receive(struct fixture *f, struct cell_sms_tpdu p, int ack)
{
	uint8_t body[64] = { 0x11, 8 + p.length, 0, !ack, 4, 3, 2, 1, 6, p.length, 0 };
	memcpy(body + 11, p.data, p.length);
	assert(cell_wms_receive(&f->w, CELL_WMS_REPORT, body, 11 + p.length, &f->event) == CELL_WMS_RECEIPT);
	assert(!f->event.part.length && f->event.ack_required == ack);
	return cell_wms_match(&f->w, &f->event, &f->result);
}

static void parsing(void)
{
	struct cell_sms_report parsed;
	struct cell_sms_tpdu p = report;
	assert(cell_sms_report(&p, &parsed) && parsed.submitted == EPOCH && parsed.discharged == EPOCH);
	assert(parsed.mr == 255 && !parsed.status);
	for (size_t n = 0; n < report.length; n++) {
		p.length = n;
		assert(!cell_sms_report(&p, &parsed));
	}
	const uint8_t bad[][2] = {
		{ 0, 0x26 }, { 0, 0x46 }, { 0, 0 }, { 2, 0 }, { 2, 20 }, { 3, 0x81 },
		{ 4, 0xfa }, { 9, 0x03 }, { 10, 0x1a }, { 11, 0x31 }, { 12, 0x23 },
		{ 13, 0x42 }, { 14, 6 }, { 15, 6 }, { 16, 0xa0 }, { 17, 0x42 }
	};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		p = report;
		p.data[bad[i][0]] = bad[i][1];
		assert(!cell_sms_report(&p, &parsed));
	}
	p = report;
	p.data[13] = 0x80;
	p.data[16] = 0x23; /* +08:00 */
	assert(cell_sms_report(&p, &parsed) && parsed.submitted == EPOCH);
	p = report;
	p.data[23] = 0x88; /* -02:00 */
	assert(cell_sms_report(&p, &parsed) && parsed.discharged == EPOCH + 7200);
	p = report;
	const uint8_t tail[] = { 7, 0, 8, 2, 0x66, 0x1f };
	memcpy(p.data + 25, tail, sizeof tail);
	p.length += sizeof tail;
	assert(cell_sms_report(&p, &parsed));
	p.length--;
	assert(!cell_sms_report(&p, &parsed));
	p.data[28] = 1;
	assert(!cell_sms_report(&p, &parsed));
	p.length = 26;
	p.data[25] = 0x80;
	assert(!cell_sms_report(&p, &parsed));
}

static void multipart(void)
{
	struct fixture f;
	init(&f);
	assert(begin(&f, &target, 1, 0));
	next(&f, 1, 255);
	assert(reply(&f, 255) == CELL_WMS_ACCEPTED && !receive(&f, report, 0));
	assert(begin(&f, &target, 71, 2));
	next(&f, 0x61, 255);
	assert(!receive(&f, report, 0)); /* no send response yet */
	assert(reply(&f, 255) == CELL_WMS_MORE);
	next(&f, 0x61, 0);
	assert(reply(&f, 0) == CELL_WMS_ACCEPTED);
	assert(!begin(&f, &target, 1, 3) && !f.w.parts);
	struct cell_sms_tpdu p = report;
	p.data[1] = 0;
	assert(receive(&f, p, 1));
	assert(f.result.sequence == 2 && f.result.part == CELL_DELIVERY_RECEIVED &&
	       f.result.overall == CELL_DELIVERY_PENDING && f.result.job == 2);
	assert(cell_wms_ack(&f.w, &f.event, 1, ++f.tx, &f.request));
	assert(f.request.message == CELL_WMS_ACK && !memcmp(f.request.body + 3, (uint8_t[]){ 4, 3, 2, 1 }, 4));
	assert(cell_wms_reply(&f.w, f.tx, CELL_WMS_ACK, ok, sizeof ok) == CELL_WMS_ACCEPTED);
	assert(!cell_wms_match(&f.w, &f.event, &f.result));
	assert(receive(&f, p, 0) && f.result.duplicate);
	p = report;
	p.data[24] = 0x21;
	assert(receive(&f, p, 0) && f.result.overall == CELL_DELIVERY_RETRYING);
	p.data[24] = 0;
	p.data[22] = 0x10;
	assert(!receive(&f, p, 0)); /* future discharge */
	f.now++;
	assert(receive(&f, p, 0) && f.result.overall == CELL_DELIVERY_RECEIVED);
	p.data[24] = 0x40;
	assert(!receive(&f, p, 0)); /* conflicting terminal report */
	f.now = EPOCH + 60;
	assert(!receive(&f, report, 0) && f.result.overall == CELL_DELIVERY_UNKNOWN);
	assert(begin(&f, &target, 1, 3));
	next(&f, 0x21, 255);
	assert(reply(&f, 255) == CELL_WMS_ACCEPTED);
	assert(!receive(&f, report, 0)); /* previous use of this MR */
	cell_wms_reset(&f.w);
	assert(!f.tracker.owner && !f.entries[0].job && !f.entries[0].recipient[0]);
}

static void identity(void)
{
	struct fixture f, other;
	const struct cell_sms_target second = { "+12025550124", 12, 255, 43 };
	init(&f);
	init(&other);
	assert(begin(&f, &target, 1, 1));
	next(&f, 0x21, 255);
	assert(reply(&f, 255) == CELL_WMS_ACCEPTED);
	struct cell_sms_tpdu p = report;
	p.data[9] = 0xf4;
	assert(!receive(&f, p, 0));
	assert(begin(&f, &second, 1, 2));
	next(&f, 0x21, 255);
	assert(reply(&f, 255) == CELL_WMS_ACCEPTED);
	assert(receive(&f, p, 0) && f.result.job == 2);
	assert(!cell_wms_match(&other.w, &f.event, &other.result));
	p = report;
	p.data[1] = 1;
	assert(!receive(&f, p, 0));
	f.now++;
	p = report;
	p.data[15] = p.data[22] = 0x10;
	assert(!receive(&f, p, 0)); /* SCTS after QMI response */
	f.now -= 2;
	assert(!receive(&f, report, 0) && !f.entries[0].job);

	const unsigned ids[] = { UINT_MAX, 511, 3 };
	for (unsigned i = 0; i < 3; i++) {
		init(&f);
		assert(begin(&f, &target, 1, 1));
		next(&f, 0x21, 255);
		assert(reply(&f, ids[i]) == CELL_WMS_ACCEPTED);
		assert(!receive(&f, report, 0) && !f.result.job);
	}
	init(&f);
	assert(begin(&f, &target, 1, 1));
	next(&f, 0x21, 255);
	assert(cell_wms_expire(&f.w, f.tx) == CELL_WMS_EXPIRED && !receive(&f, report, 0));
	init(&f);
	f.tracker.capacity = 1;
	assert(!begin(&f, &target, 71, 1) && !f.w.parts);
	init(&f);
	assert(begin(&f, &target, 71, 1));
	next(&f, 0x61, 255);
	assert(reply(&f, 0) == CELL_WMS_MORE); /* rewritten onto the next MR */
	next(&f, 0x61, 0);
	assert(reply(&f, 0) == CELL_WMS_ACCEPTED);
	p = report;
	p.data[1] = 0;
	assert(!receive(&f, p, 0));
	for (unsigned st = 1; st < 256; st++) {
		init(&f);
		assert(begin(&f, &target, 1, 1));
		next(&f, 0x21, 255);
		assert(reply(&f, 255) == CELL_WMS_ACCEPTED);
		p = report;
		p.data[24] = st;
		assert(receive(&f, p, 0) && f.result.overall != CELL_DELIVERY_RECEIVED && f.result.status == st);
	}
}

int main(void)
{
	parsing();
	multipart();
	identity();
	puts("cellular: opt-in SMS status reports, strict association and multipart delivery passed");
}
