/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_WDA_H
#define SM8750_CELLULAR_WDA_H
#include "CellularGlink.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { CELL_WDA_SERVICE = 0x1a };
enum cell_wda_state {
	CELL_WDA_IDLE, CELL_WDA_PENDING, CELL_WDA_PLAIN, CELL_WDA_UNSUPPORTED, CELL_WDA_REFUSED,
	CELL_WDA_MALFORMED, CELL_WDA_EXPIRED, CELL_WDA_STALE, CELL_WDA_QUEUE_FULL,
	CELL_WDA_CSUM_V5
};

/* Both values come from the actual provider. No guessed IPA number. */
struct cell_wda_endpoint { uint32_t type, interface_number; };
struct cell_wda {
	struct cell_link *link;
	uint32_t port, instance, node, server;
	uint16_t sequence, transaction;
	uint64_t generation;
	struct cell_wda_endpoint endpoint;
	enum cell_wda_state state;
	uint32_t rx_bytes, rx_packets, tx_bytes, tx_packets;
	uint8_t bound;
	struct cell_mpss_frame query, resume;
};

static inline int cell_wda_matches_format(const struct cell_wda *w, enum cell_map_format format)
{
	return w && ((w->state == CELL_WDA_PLAIN && format == CELL_MAP_PLAIN_V1) ||
	             (w->state == CELL_WDA_CSUM_V5 && format == CELL_MAP_CSUM_V5));
}

/* Serialized, stationary, zero-initialized storage. Dedicated QRTR client.
 * Close before recycling the link. Opening never sends a format request. */
int cell_wda_open(struct cell_wda *w, struct cell_link *link, uint32_t port, uint32_t instance);
void cell_wda_sync(struct cell_wda *w);
void cell_wda_close(struct cell_wda *w);
int cell_wda_query(struct cell_wda *w, uint64_t generation, struct cell_wda_endpoint endpoint);
void cell_wda_timeout(struct cell_wda *w, uint16_t transaction);
/* Owner confirms the same hardware endpoint, MUX, format, padding, capacity
 * and exclusive use. A successful bind restricts MAP to the reported limits. */
int cell_wda_bind_map(struct cell_wda *w, struct cell_wda_endpoint endpoint,
		      const struct cell_map_route *route);

/* Optional GLINK owner hooks. Enqueue returns 0 for unrelated local ports. */
int cell_wda_enqueue(struct cell_wda *w, const uint8_t *frame, uint32_t length);
enum cell_mpss_state cell_wda_drain(struct cell_wda *w, struct cell_mpss *client);

#ifdef __cplusplus
}
#endif
#endif
