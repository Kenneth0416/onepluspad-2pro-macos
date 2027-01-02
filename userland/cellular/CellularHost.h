/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_HOST_H
#define SM8750_CELLULAR_HOST_H
#include <stdint.h>

#define CELL_HOST_NAME "org.pjz110.cellular.network"
/* Local control socket ABI. No pointers, device identity, bearer handles,
 * raw requests, phone numbers or credentials cross the boundary. */
enum { CELL_HOST_ABI = 1, CELL_HOST_GET = 1, CELL_HOST_REPLY = 2 };
enum cell_host_stage { CELL_HOST_IDLE, CELL_HOST_ADDRESS, CELL_HOST_PUBLISH, CELL_HOST_LIVE, CELL_HOST_EXIT };

struct cell_host_snapshot {
	uint64_t generation;
	uint32_t version, stage, index, mtu;
	uint8_t family, prefix, gateway_prefix, has_gateway, dns_mask, reserved[3];
	uint8_t address[16], gateway[16], dns[2][16];
};
struct cell_host_reply {
	uint64_t generation;
	uint32_t version, stage, index, error;
};

#ifdef KERNEL
#include "CellularUplink.h"
#include "CellularInterface.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One privileged network owner per registered host. Register once for
 * the lifetime of the platform, before advertising any interface. The
 * scheduler must defer cell_host_run to the serialized owner workloop. */
struct cell_host_binding {
	struct cell_uplink *uplink;
	struct cell_interface *nic;
	const struct cell_ipa_provider *ipa;
	struct cell_ip_packet *views;
	size_t slots;
	uint8_t *storage;
	size_t bytes;
};
errno_t cell_host_register(void *owner, void (*schedule)(void *owner));
/* From configure after cell_interface_attach, keep the binding resources
 * stationary until revoke. From revoke, withdraw before ifnet detach. */
errno_t cell_host_offer(const struct cell_host_binding *binding);
void cell_host_run(void);
void cell_host_withdraw(uint64_t generation);
/* EBUSY while a client is leaving. Do not unload until successful. */
errno_t cell_host_unregister(void);
#ifdef __cplusplus
}
#endif
#endif
#endif
