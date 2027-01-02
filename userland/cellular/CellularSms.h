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

/* Snapshot only. No packet-data connection required or delivery implied. */
int cell_sms_ready(const struct cell_status *status);

/* No I/O. Counted host-order BMP code units, no terminator. Keep inputs
 * immutable and separate from output. NULL output with zero capacity sizes
 * the result. Zero return rejects the whole operation without writing. */
size_t cell_sms_encode(const struct cell_sms_target *target, const uint16_t *text,
		       size_t units, struct cell_sms_tpdu *submit, size_t slots);
/* One complete SMS-DELIVER group from one subscription, in any order.
 * Returns the text length. No addresses or timestamps are returned. */
size_t cell_sms_decode(const struct cell_sms_tpdu *deliver, size_t count,
		       uint16_t *text, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
