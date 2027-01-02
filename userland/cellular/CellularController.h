/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_CONTROLLER_H
#define SM8750_CELLULAR_CONTROLLER_H

#include "CellularHost.h"
#include "CellularRuntime.h"
#include <kern/locks.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The platform provides coherent APPS_WAN queues for this exact MAP
 * generation. Only CPU buffers are used as scratch by the BSD bridge. */
struct cell_controller_port {
	struct cell_ipa_provider ipa;
	struct cell_ip_packet *views;
	size_t slots;
	uint8_t *scratch;
	size_t bytes;
	uint32_t unit;
};

struct cell_controller_ops {
	void *owner;
	/* May run on a socket or DLIL thread. Defer, never poll inline. */
	void (*schedule)(void *owner);
	/* Return zero with a fresh lease. Release runs exactly once per
	 * successful acquisition, after DMA shutdown and DLIL detach. */
	errno_t (*acquire)(void *owner, const struct cell_ip_settings *ip,
			   struct cell_controller_port *result);
	void (*release)(void *owner, uint64_t generation);
};

struct cell_controller {
	struct cell_runtime runtime;
	struct cell_controller_ops ops;
	struct cell_wds_provider permit, grant;
	struct cell_controller_port port;
	struct cell_interface nic;
	lck_grp_t *group;
	lck_spin_t *lock;
	mbuf_t head, tail;
	uint64_t accepting, pending, leased;
	unsigned queued;
	int attached, retiring, detached, closing;
	errno_t error;
};

/* One zeroed stationary instance per registered kernel control. Serialize
 * all public calls on its workloop. Keep the scheduler valid until stop
 * succeeds and previously posted work has been drained. */
errno_t cell_controller_start(struct cell_controller *c, const struct cell_controller_ops *ops);
/* Only opens the transport. Use cell_uplink_connect on runtime.data with
 * an explicit grant. The controller supplies data.configure and .revoke. */
errno_t cell_controller_open(struct cell_controller *c, const struct cell_runtime_config *config,
			     uint8_t *intents, size_t bytes);
/* Poll on schedule, IRQ and cell_runtime_delay deadlines. Process a stable
 * GPI event only after returning its event-ring slot to the device. */
enum cell_mpss_state cell_controller_poll(struct cell_controller *c, uint64_t generation, uint64_t now);
enum cell_ipa_result cell_controller_event(struct cell_controller *c, uint64_t generation,
					    const uint8_t event[CELL_GSI_ELEMENT]);
/* Use these PM entry points with a telephony client. They reject queued
 * work on sleep and revalidate the owner before resuming MPSS traffic. */
void cell_controller_sleep(struct cell_controller *c, uint64_t generation);
errno_t cell_controller_wake(struct cell_controller *c, uint64_t generation, uint64_t now);
/* For graceful shutdown complete cell_uplink_disconnect before closing.
 * On transport loss close locally and never address an unknown handle. */
void cell_controller_close(struct cell_controller *c, uint64_t generation);
/* Retry on the workloop after EBUSY while DLIL or netd is leaving. */
errno_t cell_controller_stop(struct cell_controller *c);
#ifdef __cplusplus
}
#endif
#endif
