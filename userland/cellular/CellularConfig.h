/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_CONFIG_H
#define SM8750_CELLULAR_CONFIG_H
#include "CellularAddress.h"
#include "CellularNetwork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One privileged SystemConfiguration session per exclusive ifnet. Use a
 * zeroed record. The caller owns the session until withdraw completes. */
struct cell_config {
	struct cell_address address;
	SCDynamicStoreRef store;
	CFStringRef service;
};

/* Called after attach with the index from the driver. Activate the raw-IP
 * queues after install, then publish. An EAGAIN result from publish requires
 * waiting for the IPv6 address event. Withdraw on loss or any other error. */
int cell_config_install(struct cell_config *config, unsigned index, const struct cell_ip_settings *ip);
int cell_config_publish(struct cell_config *config, uint64_t generation);
int cell_config_read(const struct cell_config *config, uint64_t generation, struct cell_network *network);
int cell_config_withdraw(struct cell_config *config, uint64_t generation);

#ifdef __cplusplus
}
#endif
#endif
