/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_MAILBOX_H
#define SM8750_CELLULAR_MAILBOX_H

#include "QcomSmem.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Shared IPCC has one interrupt owner. It keeps its own mappings and
 * accepts only the MPSS GLINK doorbell. No address is supplied by a client. */
void cell_mailbox_init(const QcomSmem *region, void (*gate)(uint32_t, int), void (*ring)(uint32_t),
		       int (*acquire)(void), void (*release)(void));
int cell_mailbox_irq(uint32_t id);

struct cell_controller;
struct cell_runtime_config;
/* Use instead of cell_controller_open / close. Supply platform.owner,
 * active, generation and optionally pump. The binding supplies the existing
 * SMEM window and IPCC signal. notify runs in primary IRQ context, so only
 * schedule the owner workloop. Never sleep, log, allocate or poll inline. */
int cell_mailbox_open(struct cell_controller *controller, const struct cell_runtime_config *config,
		      void (*notify)(void *owner, uint64_t generation), uint8_t *intents, size_t bytes);
/* Close also on transport error. Retry EBUSY until all IRQ callbacks have
 * returned, then drain scheduled work before disposing the controller. */
int cell_mailbox_close(struct cell_controller *controller, uint64_t generation);

#ifdef __cplusplus
}
#endif
#endif
