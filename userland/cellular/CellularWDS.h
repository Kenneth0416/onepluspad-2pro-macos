/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_WDS_H
#define SM8750_CELLULAR_WDS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
struct cell_link;

enum cell_wds_action {
	CELL_WDS_BIND_MUX = 0xa2, CELL_WDS_SET_FAMILY = 0x4d,
	CELL_WDS_START_DEFAULT = 0x20, CELL_WDS_STOP_OWNED = 0x21
};
enum cell_wds_phase {
	CELL_WDS_IDLE, CELL_WDS_STARTING, CELL_WDS_OWNED, CELL_WDS_STOPPING,
	CELL_WDS_ENDED, CELL_WDS_REJECTED, CELL_WDS_UNCERTAIN
};

/* Dedicated WDS client, existing provisioned default only. The provider
 * confirms explicit permission for each action. No callbacks may reenter.
 * Keep this object stationary until session end, loss or suspend. */
struct cell_wds_provider {
	void *owner;
	int (*approve)(void *owner, enum cell_wds_action action, uint64_t generation);
};

struct cell_wds_session {
	enum cell_wds_phase phase;
	uint64_t generation;
	uint16_t transaction; /* pending action, pass to cell_wds_timeout */
	/* Internal. Never supply, persist or expose a packet handle. */
	const struct cell_wds_provider *provider;
	void *owner;
	uint32_t node, server, handle;
	uint16_t sequence;
	uint8_t submitted, first_settings, reconfigured;
};

/* Serialized link owner. Start reserves a new MAP generation. After
 * confirmed UP, the first Current Settings query uses that generation.
 * Use the latest generation for stop, including after reconfiguration. */
int cell_wds_start(struct cell_link *link, const struct cell_wds_provider *provider, uint64_t generation);
int cell_wds_stop(struct cell_link *link, const struct cell_wds_provider *provider, uint64_t generation);
void cell_wds_timeout(struct cell_link *link, uint16_t transaction);
/* Revoke locally, without starting/stopping a bearer. Refresh UIM, NAS and
 * WDS on wake. Never resume or retry a previous action automatically. */
void cell_wds_suspend(struct cell_link *link);
/* For a direct QRTR queue only. Check the original command immediately
 * before transmission and mark it only after acceptance. MPSS does both. */
int cell_wds_queued(const struct cell_link *link, uint16_t transaction, uint16_t message);
int cell_wds_submitted(struct cell_link *link, uint16_t transaction, uint16_t message);
#ifdef __cplusplus
}
#endif
#endif
