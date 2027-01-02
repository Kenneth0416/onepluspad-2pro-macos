/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularWms.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* NANPA fictional range and in-memory TLVs only. */
static const struct cell_sms_target target = { "+12025550123", 12, 255, 42 };
static const uint8_t ok[] = { 2, 4, 0, 0, 0, 0, 0 };
static const uint8_t refused[] = { 2, 4, 0, 1, 0, 0x34, 0 };
static const uint8_t accepted[] = { 1, 2, 0, 0, 1, 2, 4, 0, 0, 0, 0, 0 };
static const struct cell_status ready = {
	.source = { [CELL_UIM] = CELL_VALID, [CELL_NAS] = CELL_VALID, [CELL_WMS] = CELL_VALID },
	.sim = SIM_READY, .serving.registration = REG_REGISTERED, .sms_transport = SMS_FULL
};

static void send_parts(void)
{
	struct cell_wms w = { 0 };
	struct cell_wms_request req;
	struct cell_status lost = ready;
	struct cell_sms_tpdu parts[2], empty[2] = { 0 };
	uint16_t text[71];
	for (unsigned i = 0; i < 71; i++)
		text[i] = 0x661f;
	lost.source[CELL_WMS] = CELL_STALE;
	assert(!cell_wms_next(&w, &ready, 1, &req));
	assert(!cell_wms_begin(&w, &ready, &target, text, 71, parts, 2, 0));
	assert(!cell_wms_begin(&w, &lost, &target, text, 71, parts, 2, 1));
	assert(!cell_wms_begin(&w, &ready, &target, text, 71, parts, 1, 1));
	assert(cell_wms_begin(&w, &ready, &target, text, 71, parts, 2, 1) == 2);
	assert(!cell_wms_begin(&w, &ready, &target, text, 1, parts, 2, 1));
	assert(!cell_wms_next(&w, &ready, 0, &req));
	struct cell_sms_tpdu first = parts[0];
	assert(cell_wms_next(&w, &ready, 11, &req));
	assert(req.transaction == 11 && req.message == CELL_WMS_SEND && req.length == 160);
	assert(!memcmp(req.body, (uint8_t[]){ 1, 157, 0, 6, 154, 0, 0 }, 7));
	assert(!memcmp(req.body + 7, first.data, first.length));
	assert(!memcmp(&parts[0], empty, sizeof parts[0]));
	assert(!cell_wms_next(&w, &ready, 12, &req));
	assert(cell_wms_reply(&w, 10, CELL_WMS_SEND, ok, sizeof ok) == CELL_WMS_IGNORED);
	assert(cell_wms_reply(&w, 11, CELL_WMS_ACK, ok, sizeof ok) == CELL_WMS_IGNORED);
	assert(cell_wms_expire(&w, 12) == CELL_WMS_IGNORED && w.waiting == 11);
	assert(cell_wms_reply(&w, 11, CELL_WMS_SEND, accepted, sizeof accepted) == CELL_WMS_MORE);
	assert(w.accepted == 1 && w.has_message_id && w.message_id == 256 && !w.waiting);
	assert(!cell_wms_next(&w, &ready, 11, &req));
	assert(cell_wms_next(&w, &ready, 12, &req));
	assert(req.length == 34 && req.body[8] == 0 && req.body[25] == 2);
	assert(cell_wms_reply(&w, 11, CELL_WMS_SEND, accepted, sizeof accepted) == CELL_WMS_IGNORED);
	assert(cell_wms_reply(&w, 12, CELL_WMS_SEND, ok, sizeof ok) == CELL_WMS_ACCEPTED);
	assert(!w.has_message_id && w.accepted == 2 && !w.parts && !memcmp(parts, empty, sizeof empty));
	assert(!cell_wms_next(&w, &ready, 13, &req));

	const uint8_t bad[][14] = {
		{ 2, 4, 0, 1, 0, 0, 0 }, { 2, 4, 0, 0, 0, 1, 0 },
		{ 2, 4, 0, 0, 0, 0, 0, 1, 1, 0, 1 },
		{ 2, 4, 0, 0, 0, 0, 0, 2, 4, 0, 0, 0, 0, 0 },
		{ 2, 4, 0, 0, 0, 0, 0, 0x12, 3, 0, 0, 0, 0 },
		{ 2, 4, 0, 0, 0, 0, 0, 1, 255, 255 }
	};
	const size_t sizes[] = { 7, 7, 11, 14, 13, 10 };
	for (unsigned i = 0; i < 10; i++) {
		uint16_t tx = 20 + i;
		assert(cell_wms_begin(&w, &ready, &target, text, 71, parts, 2, 1) == 2);
		assert(cell_wms_next(&w, &ready, tx, &req));
		if (i < 6)
			assert(cell_wms_reply(&w, tx, CELL_WMS_SEND, bad[i], sizes[i]) == CELL_WMS_INVALID);
		else if (i == 6) {
			assert(cell_wms_reply(&w, tx, CELL_WMS_SEND, refused, sizeof refused) == CELL_WMS_REFUSED);
			assert(w.error == 0x34);
		} else if (i == 7) {
			assert(cell_wms_expire(&w, tx) == CELL_WMS_EXPIRED);
		} else if (i == 8) {
			assert(cell_wms_reply(&w, tx, CELL_WMS_SEND, ok, sizeof ok) == CELL_WMS_MORE);
			assert(!cell_wms_next(&w, &lost, tx + 1, &req));
		} else {
			cell_wms_reset(&w);
		}
		assert(!w.parts && !w.waiting && !memcmp(parts, empty, sizeof empty));
		assert(cell_wms_reply(&w, tx, CELL_WMS_SEND, ok, sizeof ok) == CELL_WMS_IGNORED);
		assert(!cell_wms_next(&w, &ready, tx + 1, &req));
	}
}

static void reports(void)
{
	struct cell_wms w = { 0 };
	struct cell_wms_request req;
	struct cell_wms_event event;
	const uint8_t status[] = { 1, 1, 0, 4 }, stored[] = { 0x10, 5, 0, 1, 8, 0, 0, 0 };

	assert(!cell_wms_watch(&w, 1, CELL_WMS_SEND, 1, &req));
	assert(cell_wms_watch(&w, 1, CELL_WMS_REGISTER, 1, &req));
	assert(req.message == 0x47 && req.length == 4 && !memcmp(req.body, (uint8_t[]){ 0x11, 1, 0, 1 }, 4));
	assert(cell_wms_reply(&w, 1, req.message, ok, sizeof ok) == CELL_WMS_ACCEPTED);
	assert(cell_wms_event(CELL_WMS_TRANSPORT, status, sizeof status, &event) == CELL_WMS_STATUS);
	assert(event.transport == SMS_FULL);
	assert(cell_wms_watch(&w, 2, CELL_WMS_REPORT, 0, &req));
	assert(req.message == 1 && req.length == 4 && !memcmp(req.body, (uint8_t[]){ 0x10, 1, 0, 0 }, 4));
	assert(cell_wms_reply(&w, 2, req.message, refused, sizeof refused) == CELL_WMS_REFUSED);
	assert(cell_wms_receive(&w, 1, stored, sizeof stored, &event) == CELL_WMS_STORED);
	assert(!event.part.length && !event.ack_required && !cell_wms_ack(&w, &event, 1, 3, &req));
}

#define NUMBER 11, 0x91, 0x21, 0x20, 0x55, 0x05, 0x21, 0xf3
#define DATE 0x52, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00
static const uint8_t transfer[] = {
	0x12, 1, 0, 1, 0x16, 1, 0, 1,
	0x11, 36, 0, 0, 0x78, 0x56, 0x34, 0x12, 6, 28, 0,
	0x44, NUMBER, 0, 8, DATE, 9, 6, 8, 4, 1, 7, 2, 2, 0x6c, 0xb3
};

static void incoming(void)
{
	struct cell_wms w = { 0 }, other = { 0 };
	struct cell_wms_request req;
	struct cell_wms_event event, saved;
	struct cell_sms_tpdu group[2];
	uint8_t data[sizeof transfer];
	size_t used = 0;
	uint16_t text[2];

	memcpy(data, transfer, sizeof data);
	assert(cell_wms_event(1, data, sizeof data, &event) == CELL_WMS_DELIVER);
	assert(!cell_wms_ack(&w, &event, 1, 2, &req));
	assert(cell_wms_receive(&w, 1, data, sizeof data, &event) == CELL_WMS_DELIVER);
	assert(event.count == 2 && event.sequence == 2 && event.transaction_id == 0x12345678 && event.ack_required);
	assert(!cell_wms_ack(&other, &event, 1, 2, &req));
	assert(cell_sms_collect(group, &used, 1, &event.part) == CELL_SMS_REJECTED && !used);
	assert(cell_sms_collect(group, &used, 2, &event.part) == CELL_SMS_PART && used == 1);
	assert(cell_sms_collect(group, &used, 2, &event.part) == CELL_SMS_DUPLICATE && used == 1);
	assert(cell_wms_ack(&w, &event, 1, 3, &req));
	const uint8_t ack[] = { 1, 6, 0, 0x78, 0x56, 0x34, 0x12, 1, 1, 0x12, 1, 0, 1 };
	assert(req.message == 0x37 && req.transaction == 3 && req.length == sizeof ack);
	assert(!memcmp(req.body, ack, sizeof ack));
	assert(cell_wms_reply(&w, 3, 0x37, ok, sizeof ok) == CELL_WMS_ACCEPTED);
	assert(!cell_wms_ack(&w, &event, 1, 4, &req));

	data[11] = 1;
	data[44] = 1;
	data[45] = 0x66;
	data[46] = 0x1f;
	assert(cell_wms_receive(&w, 1, data, sizeof data, &event) == CELL_WMS_DELIVER);
	assert(!event.ack_required && !cell_wms_ack(&w, &event, 1, 4, &req));
	unsigned wrong[] = { 3, 23, 25 };
	for (unsigned i = 0; i < 3; i++) {
		struct cell_sms_tpdu part = event.part;
		part.data[wrong[i]]++;
		assert(cell_sms_collect(group, &used, 2, &part) == CELL_SMS_REJECTED && used == 1);
	}
	assert(cell_sms_collect(group, &used, 2, &event.part) == CELL_SMS_COMPLETE);
	assert(cell_sms_decode(group, used, text, 2) == 2 && !memcmp(text, u"星河", 4));

	assert(cell_wms_receive(&w, 1, transfer, sizeof transfer, &saved) == CELL_WMS_DELIVER);
	assert(!cell_wms_ack(&w, &saved, 0, 4, &req) && !cell_wms_ack(&w, &saved, 1, 4, &req));
	assert(cell_wms_receive(&w, 1, transfer, sizeof transfer, &saved) == CELL_WMS_DELIVER);
	cell_wms_reset(&w);
	assert(cell_wms_receive(&w, 1, transfer, sizeof transfer, &event) == CELL_WMS_DELIVER);
	assert(!cell_wms_ack(&w, &saved, 1, 4, &req));
	saved = event;
	assert(cell_wms_receive(&w, 1, transfer, sizeof transfer, &event) == CELL_WMS_DELIVER);
	assert(!cell_wms_ack(&w, &saved, 1, 4, &req));
	for (size_t i = 0; i < sizeof transfer; i++)
		assert(!cell_wms_receive(&w, 1, transfer, i, &event) && !event.part.length && !w.ack_pending);
	const uint8_t changes[][2] = {
		{ 3, 0 }, { 7, 2 }, { 9, 35 }, { 11, 2 }, { 16, 7 }, { 17, 27 },
		{ 19, 1 }, { 29, 4 }, { 44, 0 }, { 45, 0xd8 }
	};
	for (size_t i = 0; i < sizeof changes / sizeof *changes; i++) {
		memcpy(data, transfer, sizeof data);
		data[changes[i][0]] = changes[i][1];
		assert(!cell_wms_receive(&w, 1, data, sizeof data, &event) && !event.part.length && !w.ack_pending);
	}
}

int main(void)
{
	send_parts();
	reports();
	incoming();
	puts("cellular: WMS request, response, indication and receipt tests passed");
}
