/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_MPSS_EDGE_H
#define SM8750_CELLULAR_MPSS_EDGE_H

#include "CellularGlink.h"
#include "QcomSmem.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
	CELL_MPSS_PID = 1, CELL_MPSS_IPCC_CLIENT = 2, CELL_MPSS_IPCC_SIGNAL = 0,
	CELL_MPSS_INTENT_BYTES = 5 * 0x800 + 3 * 0x2000 + 2 * 0x4400
};

/* The platform owns an already running MPSS, a fresh exclusive GLINK edge,
 * the existing coherent SMEM mapping and the MPROC mailbox. Hold them stable
 * for the entire serialized call. No power, mapping or IRQ setup is done here. */
struct cell_mpss_provider {
	void *owner;
	QcomSmem smem;
	uint64_t generation;
	uint32_t remote_pid, ipcc_client, ipcc_signal;
	int (*active)(void *owner, uint64_t generation); /* 1 only while exclusively owned */
	int (*ring)(void *owner, uint32_t client, uint32_t signal); /* nonblocking, 0 on success */
	void (*pump)(void *owner); /* optional: service/uplink work after RX, before TX */
};

struct cell_mpss_edge {
	struct cell_mpss client;
	QcomGlink glink;
	struct cell_mpss_provider provider;
	uint64_t generation;
};

/* Optional cold-start preparation. A confirmed exclusive MPSS owner
 * must supply the same local serialization and TCSR hardware mutex used
 * by the platform's other SMEM allocators. Never resets an existing FIFO.
 * The normal open path is lookup-only. */
int cell_mpss_prepare(const struct cell_mpss_provider *p, int (*acquire)(void), void (*release)(void));

/* Zeroed, stationary owner storage. Keep the separate local receive buffers
 * until close. Configure optional control, VOICE and WDA via edge->client
 * after open but before the first poll. Do not reenter any edge operation. */
int cell_mpss_edge_open(struct cell_mpss_edge *edge, const struct cell_mpss_provider *provider,
			const struct cell_mpss_route *route, uint8_t *storage, size_t bytes);
/* Schedule initially, on the MPSS GLINK rising edge, RX FIFO publication,
 * writable events and local submissions. Pass the event's original generation.
 * On DOWN or ERROR the matching owner must also withdraw published network
 * state. A stale event returns ERROR without touching the current edge. */
enum cell_mpss_state cell_mpss_edge_poll(struct cell_mpss_edge *edge, uint64_t generation);
/* Quiesce callbacks first. Close before revoking mappings or restarting MPSS. */
void cell_mpss_edge_close(struct cell_mpss_edge *edge, uint64_t generation);

#ifdef __cplusplus
}
#endif
#endif
