/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_MODEM_H
#define SM8750_CELLULAR_MODEM_H

#include "CellularController.h"
#include "CellularTelephony.h"
#ifdef __cplusplus
extern "C" {
#endif

enum cell_modem_state {
	CELL_MODEM_IDLE, CELL_MODEM_OPENING, CELL_MODEM_RUNNING, CELL_MODEM_ASLEEP,
	CELL_MODEM_DRAINING, CELL_MODEM_CLOSED
};

struct cell_modem_config {
	/* Durations in milliseconds. The worker supplies SMEM, IPCC and the
	 * serialized clock. The platform grants an already booted MPSS. */
	struct cell_runtime_config runtime;
	struct cell_phone_policy policy;
	void *owner;
	/* Provision fresh, coherent APPS_WAN GPI queues with event rings.
	 * Route their interrupt to cell_modem_signal. Quiesce in release. */
	errno_t (*acquire)(void *owner, const struct cell_ip_settings *ip, struct cell_controller_port *port);
	void (*release)(void *owner, uint64_t generation);
	/* This callback is asynchronous. Keep platform mappings powered
	 * through ASLEEP and keep the owner's storage until CLOSED. */
	void (*changed)(void *owner, uint64_t generation, enum cell_modem_state state, errno_t error);
};

/* Allocate zeroed and stationary off-stack. Use a new generation for each
 * open. Retain all external policy and callback contexts until CLOSED. */
struct cell_modem {
	struct cell_controller controller;
	struct cell_modem_config config;
	struct cell_wds_provider grant;
	uint8_t intents[CELL_MPSS_INTENT_BYTES];
	uint64_t generation;
	unsigned state, pending, sleep_requested;
};

/* Starts the worker only. A data connection, sending, calling and audio
 * all require a separate authorized client operation. */
errno_t cell_modem_start(struct cell_modem *m, const struct cell_modem_config *config);
/* IRQ safe. Generation here identifies the MPSS lifetime, not a WDS lease. */
void cell_modem_signal(struct cell_modem *m, uint64_t generation);
void cell_modem_sleep(struct cell_modem *m, uint64_t generation);
void cell_modem_wake(struct cell_modem *m, uint64_t generation);
void cell_modem_stop(struct cell_modem *m, uint64_t generation);
#ifdef __cplusplus
}
#endif
#endif
