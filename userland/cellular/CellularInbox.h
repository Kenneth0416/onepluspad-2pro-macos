/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_INBOX_H
#define SM8750_CELLULAR_INBOX_H

#include "CellularWms.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cell_inbox_group {
	uint64_t started;
	size_t first, used;
	uint8_t count;
};

struct cell_inbox_config {
	const struct cell_wms *session;
	struct cell_inbox_group *groups;
	size_t capacity;
	struct cell_sms_tpdu *parts;
	size_t slots;
	uint16_t *text;
	size_t units;
	uint64_t lifetime;
	uint64_t (*now)(void *context); /* monotonic, same units as lifetime */
	/* NULL text marks an incomplete message. Otherwise text contains the
	 * entire message. Copy synchronously and return exactly 1 to accept.
	 * Only an accepted segment can justify a later duplicate ACK. */
	int (*accept)(void *context, const struct cell_wms_event *event, const uint16_t *text, size_t units);
	void *context;
};

/* One serialized, zero-initialized inbox per authorized subscription.
 * Storage is caller-owned, exclusive and disjoint throughout the binding. */
struct cell_inbox {
	struct cell_inbox_config config;
	size_t count, reserved;
	uint64_t last;
	uint8_t busy, closing;
};

int cell_inbox_init(struct cell_inbox *box, const struct cell_inbox_config *config);
int cell_inbox_incoming(void *owner, const struct cell_wms_event *event);
size_t cell_inbox_expire(struct cell_inbox *box);
/* On disconnect or loss of consent. A reset requested inside accept takes
 * effect before incoming returns. Keep buffers alive until that return. */
void cell_inbox_reset(struct cell_inbox *box);

#ifdef __cplusplus
}
#endif
#endif
