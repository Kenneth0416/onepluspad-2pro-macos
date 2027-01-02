/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_SMS_H
#define SM8750_CELLULAR_SMS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct cell_status;

/* TS 23.040 §9.2.2.1: maximum DELIVER without an SMSC envelope. */
struct cell_sms_tpdu {
	size_t length;
	uint8_t data[1 + 12 + 2 + 7 + 1 + 140];
};

struct cell_sms_target {
	const char *e164;
	size_t length; /* includes '+', excludes a string terminator */
	uint8_t first_mr, concat_ref; /* assigned by the caller */
};

/* TS 23.040 SMS-STATUS-REPORT for an ordinary SUBMIT. Timestamps are
 * UTC Unix seconds, resolving two-digit years to 2000 through 2099.
 * recipient contains the complete counted international address field. */
struct cell_sms_report {
	uint64_t submitted, discharged;
	uint8_t recipient[10], mr, status;
};
int cell_sms_report(const struct cell_sms_tpdu *tpdu, struct cell_sms_report *out);

/* Snapshot only. No packet-data connection required or delivery implied. */
int cell_sms_ready(const struct cell_status *status);

/* No I/O. Counted host-order BMP code units, no terminator. Keep inputs
 * immutable and separate from output. NULL output with zero capacity sizes
 * the result. Zero return rejects the whole operation without writing. */
size_t cell_sms_encode(const struct cell_sms_target *target, const uint16_t *text,
		       size_t units, struct cell_sms_tpdu *submit, size_t slots);
/* Validate one plain DELIVER, including text and a possible concat UDH. */
int cell_sms_part(const struct cell_sms_tpdu *part, uint8_t *count, uint8_t *sequence);
enum cell_sms_collect_result {
	CELL_SMS_REJECTED, CELL_SMS_PART, CELL_SMS_COMPLETE, CELL_SMS_DUPLICATE
};
/* One caller-owned group per subscription and origin/reference. Start at
 * used=0. Owner clears parts on completion, expiry or subscription loss. */
enum cell_sms_collect_result cell_sms_collect(struct cell_sms_tpdu *parts, size_t *used,
					      size_t capacity, const struct cell_sms_tpdu *part);

/* One complete SMS-DELIVER group from one subscription, in any order.
 * Returns the text length. No addresses or timestamps are returned. */
size_t cell_sms_decode(const struct cell_sms_tpdu *deliver, size_t count,
		       uint16_t *text, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
