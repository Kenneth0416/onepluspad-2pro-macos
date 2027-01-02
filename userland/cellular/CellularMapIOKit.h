/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_MAP_IOKIT_H
#define SM8750_CELLULAR_MAP_IOKIT_H

#include "CellularMap.h"
#include <IOKit/IOBufferMemoryDescriptor.h>

/* Only the provider's CPU-owned, kernel-accessible windows. The owner keeps
 * the RX descriptor alive and unchanged until all packet views are released. */
size_t cell_map_encode_buffer(const cell_link *link, uint64_t generation,
			      const cell_ip_packet *packets, size_t count,
			      IOBufferMemoryDescriptor *buffer, vm_size_t offset, vm_size_t capacity);
size_t cell_map_decode_buffer(const cell_link *link, uint64_t generation,
			      IOBufferMemoryDescriptor *buffer, vm_size_t offset, vm_size_t bytes,
			      cell_ip_packet *packets, size_t slots);

#endif
