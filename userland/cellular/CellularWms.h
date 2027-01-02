/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_WMS_H
#define SM8750_CELLULAR_WMS_H

#include "Cellular.h"
#include "CellularSms.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
	CELL_WMS_REPORT = 0x0001, CELL_WMS_SEND = 0x0020, CELL_WMS_READ = 0x0022, CELL_WMS_ACK = 0x0037,
	CELL_WMS_REGISTER = 0x0047, CELL_WMS_TRANSPORT = 0x004b
};

struct cell_wms_request {
	uint16_t transaction, message;
	size_t length;
	uint8_t body[192]; /* TLVs only. Owner clears after transport handoff. */
};

enum cell_wms_result {
	CELL_WMS_IGNORED, CELL_WMS_MORE, CELL_WMS_ACCEPTED, CELL_WMS_REFUSED,
	CELL_WMS_INVALID, CELL_WMS_EXPIRED
};

enum cell_delivery_state {
	CELL_DELIVERY_UNKNOWN, CELL_DELIVERY_PENDING, CELL_DELIVERY_RETRYING,
	CELL_DELIVERY_UNCONFIRMED, CELL_DELIVERY_FAILED, CELL_DELIVERY_RECEIVED
};

struct cell_delivery_entry {
	uint64_t job, start, sent, accepted, submitted, discharged;
	uint8_t recipient[10], mr, sequence, count, status;
	enum cell_delivery_state state;
};

/* Zero initialize tracker and exclusive pool per WMS session. Set only
 * entries, capacity, lifetime (seconds), now (trusted UTC Unix seconds)
 * and context. Keep alive until reset. Owner allocates unique job IDs. */
struct cell_delivery_tracker {
	struct cell_delivery_entry *entries;
	size_t capacity;
	uint64_t lifetime;
	uint64_t (*now)(void *context);
	void *context;
	const struct cell_wms *owner;
	uint64_t last;
};

struct cell_delivery_result {
	uint64_t job;
	enum cell_delivery_state part, overall;
	uint8_t sequence, count, status, duplicate;
};

/* Zero initialize one per subscription and serialize access. Do not copy.
 * Reset on provider, subscription or grant change. The owner supplies a
 * fresh nonzero transaction for each request and validates the endpoint. */
struct cell_wms {
	struct cell_sms_tpdu *parts;
	size_t count, accepted;
	uint16_t waiting, message, error, message_id, last_transaction;
	uint8_t has_message_id;
	uint64_t receipt;
	uint32_t ack_id;
	uint8_t ack_pending, ack_ims, ack_has_ims;
	struct cell_delivery_tracker *tracker;
	uint64_t job;
};

/* Explicit approval for this exact text and target. Returns the number of
 * segments. Reserve parts exclusively through the final reply or reset.
 * next prepares one segment. Only MORE permits another segment of the job. */
size_t cell_wms_begin(struct cell_wms *w, const struct cell_status *status,
		      const struct cell_sms_target *target, const uint16_t *text, size_t units,
		      struct cell_sms_tpdu *parts, size_t capacity, int confirmed);
/* Optional, only between a successful begin and the first next. A failed
 * reservation cancels this unsent job. Ordinary begin never requests SRR. */
int cell_wms_request_reports(struct cell_wms *w, struct cell_delivery_tracker *tracker, uint64_t job);
size_t cell_wms_expire_reports(struct cell_wms *w);
int cell_wms_next(struct cell_wms *w, const struct cell_status *status,
		  uint16_t tx, struct cell_wms_request *out);
int cell_wms_watch(struct cell_wms *w, uint16_t tx, uint16_t message, int enable,
		   struct cell_wms_request *out);
/* ACCEPTED means QMI success, never proof of delivery to a recipient. */
enum cell_wms_result cell_wms_reply(struct cell_wms *w, uint16_t tx, uint16_t message,
				    const uint8_t *body, size_t length);
enum cell_wms_result cell_wms_expire(struct cell_wms *w, uint16_t tx);
void cell_wms_reset(struct cell_wms *w);

enum cell_wms_kind {
	CELL_WMS_NONE, CELL_WMS_STATUS, CELL_WMS_STORED, CELL_WMS_DELIVER, CELL_WMS_RECEIPT
};
struct cell_wms_event {
	enum cell_wms_kind kind;
	enum cell_sms_transport transport;
	struct cell_sms_tpdu part;
	struct cell_sms_report report;
	uint8_t count, sequence, ack_required, has_ims, ims;
	uint32_t transaction_id;
	const struct cell_wms *owner;
	uint64_t receipt;
	uint64_t notice; /* Optional single-use service token, never a storage index. */
};

/* Authorized provider indications only. A stored notification carries no
 * readable index here. Clear event after use. No request is ever emitted. */
enum cell_wms_kind cell_wms_event(uint16_t message, const uint8_t *body, size_t length,
				  struct cell_wms_event *event);
enum cell_wms_kind cell_wms_receive(struct cell_wms *w, uint16_t message,
				    const uint8_t *body, size_t length, struct cell_wms_event *event);
/* Call synchronously on CELL_WMS_RECEIPT before deciding whether to ACK.
 * No positive delivery result for an uncorrelated or expired report. */
int cell_wms_match(struct cell_wms *w, const struct cell_wms_event *event,
		   struct cell_delivery_result *result);
/* Only receive can issue a receipt. The owner must accept the current
 * segment before requesting its positive ACK. Pass accepted=0 to discard. */
int cell_wms_ack(struct cell_wms *w, const struct cell_wms_event *event, int accepted,
		 uint16_t tx, struct cell_wms_request *out);

#ifdef __cplusplus
}
#endif
#endif
