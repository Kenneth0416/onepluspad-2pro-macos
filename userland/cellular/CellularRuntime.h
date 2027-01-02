/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_RUNTIME_H
#define SM8750_CELLULAR_RUNTIME_H
#include "CellularMpssEdge.h"
#include "CellularService.h"
#include "CellularUplink.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cell_runtime_config {
	struct cell_mpss_provider platform;
	struct cell_mpss_route route;
	uint32_t wda_port, wda_instance, voice_instance;
	struct cell_uplink_config data;
	struct cell_consumer consumer;
	uint32_t events; /* Optional CELL_EVENTS_* status subscriptions. */
	uint64_t request_timeout; /* same monotonic clock units as data.timeout */
	uint8_t prepare_smem; /* mailbox only, opt in on confirmed cold boot */
};
struct cell_runtime_watch {
	uint64_t since;
	uint16_t transaction;
};
struct cell_runtime {
	struct cell_mpss_edge edge;
	struct cell_mpss_provider platform;
	struct cell_wda wda;
	struct cell_uplink data;
	struct cell_service service;
	struct cell_runtime_watch status[CELL_STATUS_COUNT], request[CELL_ACTION_CHANNELS];
	uint64_t now, timeout;
	uint32_t radios, events;
	int service_error;
	uint8_t paused, pumped;
};

/* Zeroed provider-owned storage, one serialized event loop per MPSS edge.
 * Calls never confer consent. Use cell_uplink_connect on runtime.data or
 * cell_service_* on runtime.service from the authorized owner. On opening,
 * only service discovery and read-only queries are automatic. */
int cell_runtime_open(struct cell_runtime *runtime, const struct cell_runtime_config *config,
		      uint8_t *intents, size_t bytes);
enum cell_mpss_state cell_runtime_poll(struct cell_runtime *runtime, uint64_t generation, uint64_t now);
/* Earliest pending timeout in owner ticks, UINT64_MAX when no timer is due.
 * Poll also on IRQ, writable, grant changes and local submissions. */
uint64_t cell_runtime_delay(const struct cell_runtime *runtime, uint64_t now);
void cell_runtime_sleep(struct cell_runtime *runtime, uint64_t generation);
int cell_runtime_wake(struct cell_runtime *runtime, uint64_t generation, uint64_t now);
void cell_runtime_close(struct cell_runtime *runtime, uint64_t generation);
#ifdef __cplusplus
}
#endif
#endif
