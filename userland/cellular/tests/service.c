/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularService.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct cell_link link;
static struct cell_service service;
static struct cell_completion last;
static struct cell_wms_receipt ack[2];
static QcomQrtr peer;
static uint8_t wire[512];
static uint32_t bytes, received;
static uint64_t ticket, seconds = 1735689600ULL;
static int granted = 1;
static int active(void *owner)
{
	assert(owner == &service);
	return granted;
}
enum { LOCAL = 7, PEER = 9, FIRST = 60, SMS = 81, VOICE = 82 };

static int output(void *ctx, const uint8_t *frame, uint32_t n)
{
	(void)ctx;
	assert(n <= sizeof wire);
	memcpy(wire, frame, n);
	bytes = n;
	return 0;
}

static int input(void *ctx, const uint8_t *frame, uint32_t n)
{
	(void)ctx;
	return cell_receive(&link, frame, n);
}

static void change(void *owner, const struct cell_completion *result)
{
	assert(owner == &service);
	last = *result;
}

static int accept(void *owner, const struct cell_wms_event *event)
{
	if (event->kind == CELL_WMS_STORED) {
		ticket = event->notice;
		return 0;
	}
	assert(owner == &service && event->kind == CELL_WMS_DELIVER);
	if (event->notice)
		assert(event->notice == ticket && !event->ack_required && event->has_ims && event->ims);
	uint16_t text;
	assert(cell_sms_decode(&event->part, 1, &text, 1) == 1 && text == 0x6c34);
	received++;
	return event->transaction_id != 3;
}

static uint64_t now(void *owner)
{
	(void)owner;
	return seconds;
}

static int delivery(void *owner, const struct cell_delivery_result *r)
{
	assert(owner == &service && r->job == 87 && r->overall == CELL_DELIVERY_RECEIVED);
	return 1;
}

static int message(void *owner, const struct cell_wms_event *e, const uint16_t *text, size_t units)
{
	assert(units == 1 && text[0] == 0x6c34);
	return accept(owner, e);
}

static void answer(unsigned source, unsigned id, uint16_t tid)
{
	uint8_t message[] = { 2, tid, tid >> 8, id, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0 };
	assert(tid && wire[12] == FIRST + source && wire[QCOM_QRTR_HEADER + 3] == id);
	assert(!qcom_qrtr_send_data(&peer, source == CELL_WMS ? SMS : VOICE,
				    LOCAL, FIRST + source, message, sizeof message));
	assert(last.transaction == tid && last.event == CELL_REPLY);
}

static void subscriptions(void)
{
	const uint32_t server[] = { 91,92,0,0,93 };
	const uint8_t tags[] = { 0x2e,3,0,0,0x22 };
	const uint8_t tlvs[][8] = {
		{ 1,4,0,1,0,0,0 }, { 0x13,1,0,1,0x19,1,0,1 }, {0}, {0}, { 0x10,1,0,1,0x11,1,0,1 }
	};
	assert(!qcom_qrtr_add_service(&peer, 0x0b, 1, server[0], NULL, NULL));
	assert(!qcom_qrtr_add_service(&peer, 3, 2, server[1], NULL, NULL));
	assert(!qcom_qrtr_add_service(&peer, 0x21, 5, server[4], NULL, NULL));
	assert(!cell_events_request(&link, CELL_WMS, 1));
	for (unsigned i = 0; i < CELL_SOURCES; i++) {
		if (!server[i])
			continue;
		if (i == CELL_IMSA)
			link.serial = link.waiting[CELL_IMS_REG] - 1;
		uint16_t tx = cell_events_request(&link, i, 1);
		assert(tx && tx != link.waiting[i] && service.control.events[i] == CELL_PENDING);
		assert(i != CELL_IMSA || tx != link.waiting[CELL_IMS_REG]);
		assert(wire[QCOM_QRTR_HEADER + 3] == tags[i]);
		assert(!memcmp(wire + QCOM_QRTR_HEADER + 7, tlvs[i], i == CELL_UIM ? 7 : 8));
		if (i == CELL_NAS) {
			uint8_t signal[] = { 4,0,0,0x51,0,9,0, 0x14,6,0,0xb0,0xf9,0x98,0xff,10,0 };
			assert(!qcom_qrtr_send_data(&peer, server[i], LOCAL, FIRST+i, signal, sizeof signal));
			assert(service.control.signal.lte && service.control.events[i] == CELL_PENDING);
		}
		uint8_t reply[] = { 2,tx,tx >> 8,tags[i],0,i == CELL_UIM ? 14 : 7,0,
				    2,4,0,0,0,0,0, 0x10,4,0,1,0,0,0 };
		assert(!qcom_qrtr_send_data(&peer, server[i], LOCAL, FIRST+i, reply, i == CELL_UIM ? 21 : 14));
		assert(service.control.events[i] == CELL_VALID);
	}
	assert(service.control.signal.lte);
	assert(cell_events_request(&link, CELL_IMSA, 0));
	cell_control_expire(&link, CELL_IMSA, cell_action_for(&service.control, CELL_IMSA)->tid);
	assert(service.control.events[CELL_IMSA] == CELL_EXPIRED);
}

int main(void)
{
	const uint32_t ids[CELL_SOURCES] = { 1, 2, 3, 4, 5 };
	struct cell_consumer c = { &service, ack, 2, change, accept, delivery, active };
	assert(!cell_start(&link, output, NULL, LOCAL, FIRST, ids));
	assert(!cell_watch_voice(&link, 6));
	assert(!cell_service_open(&service, &link, NULL, &c));
	qcom_qrtr_init(&peer, PEER, input, NULL);
	assert(!qcom_qrtr_receive(&peer, wire, bytes));
	assert(!qcom_qrtr_add_service(&peer, 5, 4, SMS, NULL, NULL));
	assert(!qcom_qrtr_add_service(&peer, 9, 6, VOICE, NULL, NULL));
	assert(!cell_service_watch(&service, CELL_WMS, CELL_WMS_REPORT, 1));
	subscriptions();
	/* Other clients already supplied an attached subscription. */
	link.status.source[CELL_UIM] = link.status.source[CELL_NAS] = CELL_VALID;
	link.status.sim = SIM_READY;
	link.status.serving.registration = REG_REGISTERED;
	uint8_t status[] = { 4, 0, 0, 0x4b, 0, 4, 0, 1, 1, 0, 4 };
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, status, sizeof status));
	assert(cell_sms_ready(&link.status));
	answer(CELL_WMS, 1, cell_service_watch(&service, CELL_WMS, 1, 1));
	assert(service.listening);
	uint16_t text[71];
	for (unsigned i = 0; i < 71; i++)
		text[i] = 0x6c34;
	struct cell_sms_tpdu segments[2], empty[2] = { 0 };
	const struct cell_sms_target to = { "+12025550123", 12, 1, 2 };
	assert(!cell_service_send(&service, &to, text, 71, segments, 2, 0));
	uint16_t first = cell_service_send(&service, &to, text, 71, segments, 2, 1);
	assert(first && service.sms.count == 2 && bytes > 160);
	uint8_t mt[] = { 4,0,0,1,0,32,0, 0x11,29,0,0,3,0,0,0,6,21,0,
		0,11,0x91,0x21,0x20,0x55,0x05,0x21,0xf3,0,8,0x52,0x10,0x10,0,0,0,0,2,0x6c,0x34 };
	for (unsigned id = 3; id; id--) {
		mt[11] = (uint8_t)id;
		assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, mt, sizeof mt));
	}
	assert(received == 3 && service.count == 2 && !cell_service_pump(&service));
	answer(CELL_WMS, 0x20, first);
	assert(last.sms == CELL_WMS_MORE);
	for (unsigned id = 2; id; id--) {
		assert(cell_service_pump(&service) == 1 && wire[QCOM_QRTR_HEADER + 10] == id);
		answer(CELL_WMS, CELL_WMS_ACK, service.sms.waiting);
	}
	assert(cell_service_pump(&service) == 1);
	assert(service.sms.waiting != first);
	answer(CELL_WMS, 0x20, service.sms.waiting);
	assert(last.sms == CELL_WMS_ACCEPTED && service.sms.accepted == 2 && !service.sms.parts);
	assert(!memcmp(segments, empty, sizeof empty));
	struct cell_delivery_entry entry;
	struct cell_delivery_tracker t = { .entries = &entry, .capacity = 1, .lifetime = 60, .now = now };
	uint16_t tracked = cell_service_send_tracked(&service, &to, text, 1, segments, 2, 1, &t, 87);
	assert(tracked && (wire[QCOM_QRTR_HEADER + QCOM_QMI_HEADER + 7] & 0x20));
	uint8_t accepted[] = { 2,tracked,tracked >> 8,0x20,0,12,0,2,4,0,0,0,0,0,1,2,0,1,0 };
	uint8_t report[] = { 4,0,0,1,0,36,0,0x11,33,0,0,4,3,2,1,6,25,0,
		6,1,11,0x91,0x21,0x20,0x55,0x05,0x21,0xf3,
		0x52,0x10,0x10,0,0,0,0,0x52,0x10,0x10,0,0,0,0,0 };
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, accepted, sizeof accepted));
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, report, sizeof report));
	assert(entry.state == CELL_DELIVERY_RECEIVED && service.count == 1);
	assert(cell_service_pump(&service) == 1);
	answer(CELL_WMS, CELL_WMS_ACK, service.sms.waiting);
	uint8_t call[] = { 4,0,0,0x2e,0,11,0, 1,8,0,1, 7,2,2,2,4,0,0 };
	assert(!qcom_qrtr_send_data(&peer, VOICE, LOCAL, FIRST + CELL_VOICE, call, sizeof call));
	assert(service.voice.valid && service.voice.count == 1);
	uint64_t rev = service.voice.revision;
	assert(!cell_service_action(&service, rev - 1, 7, CELL_VOICE_ANSWER, 1));
	uint16_t tid = cell_service_action(&service, rev, 7, CELL_VOICE_ANSWER, 1);
	assert(tid && !service.voice.valid);
	cell_control_expire(&link, CELL_VOICE, tid);
	assert(last.event == CELL_UNCERTAIN && !service.voice.waiting);
	assert(cell_service_send(&service, &to, text, 71, segments, 2, 1));
	cell_service_pause(&service);
	assert(service.control.events[CELL_NAS] == CELL_OFFLINE && service.control.events[CELL_IMSA] == CELL_OFFLINE);
	assert(!service.voice.valid && !service.sms.parts && !memcmp(segments, empty, sizeof empty));
	assert(!cell_service_calls(&service));
	cell_service_resume(&service);
	struct cell_inbox_group group[2];
	uint16_t decoded[80];
	struct cell_inbox_config config = {
		.groups = group, .capacity = 2, .parts = segments, .slots = 2,
		.text = decoded, .units = 80, .lifetime = 60, .now = now, .accept = message, .context = &service
	};
	assert(!cell_service_inbox(&service, &config));
	assert(!cell_service_storage(&service, now, 10));
	answer(CELL_WMS, 1, cell_service_watch(&service, CELL_WMS, 1, 1));
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, mt, sizeof mt));
	assert(received == 4 && service.count == 1);
	/* Stored indications are opt-in, single-use and never trigger an
	 * automatic read, including when the transfer ACK queue drains. */
	uint8_t stored[] = { 4,0,0,1,0,16,0, 0x10,5,0,1,4,3,2,1, 0x12,1,0,1, 0x16,1,0,1 };
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, stored, sizeof stored));
	assert(ticket && !cell_service_read_notice(&service, ticket, 1));
	assert(cell_service_pump(&service) == 1);
	answer(CELL_WMS, CELL_WMS_ACK, service.sms.waiting);
	assert(!cell_service_pump(&service) && !cell_service_read_notice(&service, ticket, 0));
	uint64_t replaced = ticket;
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, stored, sizeof stored));
	assert(ticket > replaced && !cell_service_read_notice(&service, replaced, 1));
	uint16_t tx = cell_service_read_notice(&service, ticket, 1);
	const uint8_t request[] = { 1,5,0,1,4,3,2,1, 0x10,1,0,1, 0x11,1,0,1 };
	assert(tx && wire[QCOM_QRTR_HEADER + 3] == CELL_WMS_READ);
	assert(!memcmp(wire + QCOM_QRTR_HEADER + 7, request, sizeof request));
	/* Raw Read includes the zero-length SMSC octet before the TPDU. */
	uint8_t raw[43] = { 2,tx,tx >> 8,0x22,0,36,0, 2,4,0,0,0,0,0, 1,26,0,1,6,22,0,0 };
	memcpy(raw + 22, mt + 18, 21);
	raw[22 + 16] = 0x10; /* Distinct from the transfer already in the inbox. */
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, raw, sizeof raw));
	assert(last.sms == CELL_WMS_ACCEPTED);
	assert(received == 5 && !service.count);
	assert(!cell_service_read_notice(&service, ticket, 1));
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, stored, sizeof stored));
	seconds += 10;
	assert(!cell_service_read_notice(&service, ticket, 1));
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, stored, sizeof stored));
	tx = cell_service_read_notice(&service, ticket, 1);
	assert(tx);
	raw[1] = tx;
	raw[2] = tx >> 8;
	raw[17] = 2; /* mobile originated */
	assert(!qcom_qrtr_send_data(&peer, SMS, LOCAL, FIRST + CELL_WMS, raw, sizeof raw));
	assert(last.sms == CELL_WMS_INVALID && received == 5 && !service.count);
	granted = 0;
	assert(!cell_service_calls(&service) && !cell_service_send(&service, &to, text, 1, segments, 2, 1));
	granted = 1;
	assert(cell_service_calls(&service));
	cell_service_close(&service);
	assert(!link.control && !service.link && !memcmp(segments, empty, sizeof empty));
	cell_stop(&link);
	puts("QRTR service: outbound segments, inbound receipts, call revision and suspension passed");
	return 0;
}
