/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_ADDRESS_H
#define SM8750_CELLULAR_ADDRESS_H
#include "Cellular.h"
#include <net/if.h>

#ifdef __cplusplus
extern "C" {
#endif
/* Authorized network owner only. Obtain the index and generation from
 * the attached interface, never by selecting the first cellular device. */
struct cell_address {
	struct cell_ip_settings ip;
	unsigned index;
	char name[IFNAMSIZ];
};

/* Return an errno value. Start with zeroed storage. Remove before detach.
 * ready may return EAGAIN during IPv6 duplicate address detection. */
int cell_address_add(struct cell_address *address, unsigned index, const struct cell_ip_settings *settings);
int cell_address_ready(const struct cell_address *address, uint64_t generation);
int cell_address_remove(struct cell_address *address, uint64_t generation);
#ifdef __cplusplus
}
#endif
#endif
