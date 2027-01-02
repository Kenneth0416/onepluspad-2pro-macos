/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_BSD_H
#define SM8750_CELLULAR_BSD_H

#include "CellularMap.h"
#include <sys/types.h>
#include <sys/kernel_types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The provider owns this already configured raw IP interface and its
 * callbacks. Keep storage and views separate, CPU-owned and exclusively
 * available to the port until cancellation. Nothing registers an ifnet. */
struct cell_bsd_provider {
	ifnet_t interface;
	void *owner; /* exact ifnet softc */
	struct cell_ip_packet *views;
	size_t slots;
	uint8_t *storage; /* contiguous IP staging followed by a MAP aggregate */
	size_t bytes;
	/* Nonblocking. Copy the entire aggregate before returning success.
	 * Never retain the pointer. Check the generation again at hardware
	 * submission. cancel must revoke all outstanding work of that generation. */
	errno_t (*submit)(void *owner, uint64_t generation, const uint8_t *map, size_t bytes);
	void (*cancel)(void *owner, uint64_t generation);
};

struct cell_bsd_port {
	struct cell_map_sink sink;
	struct cell_link *link;
	uint64_t generation;
	struct cell_bsd_provider provider;
};

/* A zeroed stationary port. Serialize all calls with the link, including
 * interface teardown. Bind and address-change recheck may sleep. Never
 * reenter from provider callbacks or release the controller during a call. */
errno_t cell_bsd_bind(struct cell_bsd_port *port, struct cell_link *link, uint64_t generation,
		      const struct cell_bsd_provider *provider);
errno_t cell_bsd_recheck(struct cell_bsd_port *port, uint64_t generation);
/* Cancel before ifnet detach. WDS and MAP invalidation do this automatically. */
void cell_bsd_cancel(struct cell_bsd_port *port, uint64_t generation);
/* The controller's output path transfers ownership of every packet, even on
 * failure. Pass the original generation if delivery to the owner was queued. */
errno_t cell_bsd_output(struct cell_bsd_port *port, uint64_t generation, ifnet_t interface, mbuf_t packets);
/* The input is borrowed from the provider for the duration of this call. */
errno_t cell_bsd_input(struct cell_bsd_port *port, uint64_t generation, const uint8_t *map, size_t bytes);

#ifdef __cplusplus
}
#endif
#endif
