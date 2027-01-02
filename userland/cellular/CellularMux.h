/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_MUX_H
#define SM8750_CELLULAR_MUX_H

#include "CellularMap.h"
#include "CellularWDS.h"
#include "QcomQrtr.h"

#ifdef __cplusplus
extern "C" {
#endif

enum cell_mux_phase {
	CELL_MUX_OFF, CELL_MUX_BINDING, CELL_MUX_BOUND, CELL_MUX_SELECTING, CELL_MUX_READY,
	CELL_MUX_REFUSED, CELL_MUX_EXPIRED, CELL_MUX_LOST
};

struct cell_mux_target {
	uint32_t endpoint_type, interface_number, mux_id;
	enum cell_map_family family; /* one of CELL_MAP_IPV4 or CELL_MAP_IPV6 */
};

struct cell_mux {
	enum cell_mux_phase phase;
	struct cell_mux_target target;
	uint64_t generation;
	const struct cell_wds_provider *provider;
	void *owner;
	uint32_t node, server, instance;
	uint16_t transaction;
	uint8_t submitted;
};

/* Optional. One exclusive, idle WDS client per family. The owner explicitly
 * approves Bind, Set Family and Start separately for the same generation.
 * Retain the provider until session end, loss or suspend. No implicit Start. */
int cell_mux_bind(struct cell_link *link, const struct cell_wds_provider *provider,
		  uint64_t generation, struct cell_mux_target target);
int cell_mux_set_family(struct cell_link *link, const struct cell_wds_provider *provider, uint64_t generation);
void cell_mux_timeout(struct cell_link *link, uint16_t transaction);

/* Serialized WDS/transport owner hooks, including direct-QRTR handoff. */
int cell_mux_queued(const struct cell_link *link, uint16_t transaction, uint16_t message);
int cell_mux_submitted(struct cell_link *link, uint16_t transaction, uint16_t message);
void cell_mux_reply(struct cell_link *link, const QcomQmiMessage *message, int complete);
void cell_mux_lost(struct cell_link *link);
void cell_mux_status(struct cell_link *link);
int cell_mux_start_allowed(const struct cell_link *link, const struct cell_wds_provider *provider, uint64_t generation);
int cell_mux_map_allowed(const struct cell_link *link, const struct cell_map_route *route);

#ifdef __cplusplus
}
#endif
#endif
