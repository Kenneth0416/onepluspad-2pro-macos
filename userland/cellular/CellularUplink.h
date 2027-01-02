/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_UPLINK_H
#define SM8750_CELLULAR_UPLINK_H
#include "CellularWda.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One client and one IP family. A second family requires another dedicated
 * WDS port and its own confirmed endpoint. No APN or profile is written. */
enum cell_uplink_phase {
	CELL_LINK_IDLE, CELL_LINK_DISCOVERY, CELL_LINK_BIND, CELL_LINK_FAMILY, CELL_LINK_START,
	CELL_LINK_SETTINGS, CELL_LINK_FORMAT, CELL_LINK_CONFIGURING, CELL_LINK_CONFIGURED,
	CELL_LINK_STOP, CELL_LINK_RETRY, CELL_LINK_PAUSED, CELL_LINK_FAILED
};
struct cell_uplink_config {
	const struct cell_wds_provider *provider;
	struct cell_mux_target target;
	struct cell_map_limit rx, tx;
	/* Monotonic owner clock units. Zero reconnect disables reconnect.
	 * approve() is still required separately for every new WDS action. */
	uint64_t timeout, reconnect;
	/* Return 0 to accept configuration work. Confirm asynchronously with
	 * cell_uplink_configured after the matching address and MTU are live. */
	int (*configure)(void *owner, const struct cell_ip_settings *ip);
	void (*revoke)(void *owner, uint64_t generation);
	/* Zero preserves plain v1. A v5 provider must select the checksum-only
	 * path explicitly. Neither selection can override the WDA response. */
	enum cell_map_format format;
};

struct cell_uplink {
	struct cell_link *link;
	struct cell_uplink_config config;
	enum cell_uplink_phase phase;
	uint64_t generation, since, clock;
	uint8_t published, wanted, was_up;
};

/* Serialized, stationary owner. Never reenter a link from a callback.
 * Bind after cell_start or to the stationary link inside cell_mpss.
 * Call step after processing input and at the requested deadlines, before
 * draining GLINK. CONFIGURED says nothing about internet reachability. */
int cell_uplink_open(struct cell_uplink *u, struct cell_link *link, const struct cell_uplink_config *config);
int cell_uplink_connect(struct cell_uplink *u, uint64_t now);
enum cell_uplink_phase cell_uplink_step(struct cell_uplink *u, uint64_t now);
int cell_uplink_configured(struct cell_uplink *u, uint64_t generation, int success);
int cell_uplink_disconnect(struct cell_uplink *u, uint64_t now);
void cell_uplink_suspend(struct cell_uplink *u);
int cell_uplink_wake(struct cell_uplink *u, uint64_t now);
/* Local revocation only. For graceful shutdown disconnect and finish Stop
 * first. Never stop a handle whose ownership cannot be confirmed. */
void cell_uplink_close(struct cell_uplink *u);

#ifdef __cplusplus
}
#endif
#endif
