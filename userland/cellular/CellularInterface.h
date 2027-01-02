/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_INTERFACE_H
#define SM8750_CELLULAR_INTERFACE_H
#include "CellularBSD.h"
#include "CellularIpa.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One dedicated raw-IP ifnet per verified family and data generation.
 * No mutable link state is accessed on a DLIL output thread. */
struct cell_interface_ops {
	void *context;
	/* Nonblocking enqueue on the provider workloop. On success take ownership
	 * and deliver to cell_interface_transfer, or free on cancellation. */
	errno_t (*queue_output)(void *context, uint64_t generation, mbuf_t packets);
	/* Optional when using the built-in GSI data path. */
	errno_t (*submit)(void *context, uint64_t generation, const uint8_t *data, size_t length);
	void (*cancel)(void *context, uint64_t generation);
	/* Notify only. Called from DLIL, possibly inside detach. Do not free until
	 * all work is drained and the owner has returned from the initiating call. */
	void (*detached)(void *context, uint64_t generation);
};

struct cell_interface {
	struct cell_interface_ops ops;
	struct cell_bsd_port port;
	struct cell_ipa ipa;
	struct cell_link *link;
	ifnet_t ifp;
	uint64_t generation;
	uint32_t family, mtu;
	unsigned active, detached;
};

/* Keep zero-initialized storage stationary. Attach publishes an inactive
 * interface. The authorized network owner assigns the WDS address before
 * activate. After an attach that reached DLIL, wait for detached even on
 * protocol plumbing failure. Calls on the owner thread may sleep. */
errno_t cell_interface_attach(struct cell_interface *nic, struct cell_link *link, uint64_t generation,
			      uint32_t unit, const struct cell_interface_ops *ops);
errno_t cell_interface_activate(struct cell_interface *nic, struct cell_ip_packet *views, size_t slots,
				uint8_t *storage, size_t bytes);
errno_t cell_interface_activate_ipa(struct cell_interface *nic, struct cell_ip_packet *views, size_t slots,
				    uint8_t *storage, size_t bytes, const struct cell_ipa_provider *hw);
enum cell_ipa_result cell_interface_event(struct cell_interface *nic, uint64_t generation,
					   const uint8_t event[CELL_GSI_ELEMENT]);
errno_t cell_interface_transfer(struct cell_interface *nic, uint64_t generation, mbuf_t packets);
errno_t cell_interface_detach(struct cell_interface *nic);

#ifdef __cplusplus
}
#endif
#endif
