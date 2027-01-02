/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_SERVICE_H
#define SM8750_CELLULAR_SERVICE_H
#include "CellularControl.h"
#include "CellularGlink.h"
#include "CellularInbox.h"
#include "CellularVoice.h"
#include "CellularWmsInternal.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cell_completion {
	enum cell_source source;
	enum cell_control_event event;
	uint16_t message, transaction;
	enum cell_wms_result sms;
	enum cell_voice_result voice;
};

/* One authorized consumer per subscription. Both callbacks run on the link's
 * serial owner and must not reenter it. Copy borrowed data before returning.
 * Returning 1 for a delivered segment accepts responsibility for that segment
 * and permits the matching protocol ACK. A stored notice is never auto-read. */
struct cell_consumer {
	void *owner;
	struct cell_wms_receipt *receipts; /* optional storage for bursts */
	size_t capacity;
	void (*changed)(void *owner, const struct cell_completion *result);
	int (*incoming)(void *owner, const struct cell_wms_event *event);
	int (*delivery)(void *owner, const struct cell_delivery_result *result);
	int (*active)(void *owner); /* optional revocation check, including delayed GLINK TX */
};
enum { CELL_STORED_SLOTS = 16 };
struct cell_stored_state {
	struct cell_wms_notice queue[CELL_STORED_SLOTS], reading;
	uint64_t (*now)(void *owner);
	uint64_t last, lifetime;
};
struct cell_service {
	struct cell_link *link;
	struct cell_mpss *mpss;
	struct cell_consumer consumer;
	struct cell_control control;
	struct cell_voice voice;
	struct cell_wms sms;
	struct cell_inbox inbox;
	struct cell_wms_receipt single;
	struct cell_stored_state stored;
	uint64_t notice_sequence;
	size_t head, count;
	uint8_t listening, enable_pending, suspended;
};

/* Start with zeroed stationary storage. Pass the bound MPSS before the first
 * poll, or NULL for synchronous direct QRTR. Enable the optional VOICE port
 * separately. Stop before destroying the link or changing the grant. */
int cell_service_open(struct cell_service *s, struct cell_link *link, struct cell_mpss *mpss,
		      const struct cell_consumer *consumer);
/* Optional before enabling REPORT. The service supplies the session. A
 * service reset erases all pooled segments and requires a fresh binding. */
int cell_service_inbox(struct cell_service *s, const struct cell_inbox_config *config);
/* Optional before enabling REPORT. Use monotonic owner ticks and a short
 * lifetime. The incoming callback receives an opaque ticket for new 3GPP
 * notifications. Only the same consumer can request a single unread MT
 * message after the callback returns. No listing, deletion or tag changes. */
int cell_service_storage(struct cell_service *s, uint64_t (*now)(void *owner), uint64_t lifetime);
uint16_t cell_service_read_notice(struct cell_service *s, uint64_t ticket, int confirmed);
void cell_service_close(struct cell_service *s);
void cell_service_pause(struct cell_service *s);
void cell_service_resume(struct cell_service *s);
/* Run after inbound processing, before GLINK drain. Only a successful WMS
 * reply advances an approved multipart submission. No retries on timeout. */
int cell_service_pump(struct cell_service *s);
uint16_t cell_service_watch(struct cell_service *s, enum cell_source source, uint16_t message, int enable);
uint16_t cell_service_send(struct cell_service *s, const struct cell_sms_target *target,
			   const uint16_t *text, size_t units, struct cell_sms_tpdu *storage,
			   size_t slots, int confirmed);
/* Requires an active REPORT subscription. Keep the tracker bound to this
 * consumer until service reset. Pass a fresh job ID for each message. */
uint16_t cell_service_send_tracked(struct cell_service *s, const struct cell_sms_target *target,
				   const uint16_t *text, size_t units, struct cell_sms_tpdu *storage,
				   size_t slots, int confirmed, struct cell_delivery_tracker *tracker, uint64_t job);
uint16_t cell_service_calls(struct cell_service *s);
uint16_t cell_service_dial(struct cell_service *s, const char *number, size_t length, int confirmed);
uint16_t cell_service_action(struct cell_service *s, uint64_t revision, uint8_t id,
			     uint16_t message, int confirmed);

#ifdef __cplusplus
}
#endif
#endif
