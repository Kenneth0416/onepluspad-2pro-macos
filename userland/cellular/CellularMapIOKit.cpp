/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularMapIOKit.h"

/* XNU IOBufferMemoryDescriptor.cpp:905-926 checks offset, wrap and length.
 * Submit exactly the returned byte count, never the descriptor's capacity. */
size_t cell_map_encode_buffer(const cell_link *link, uint64_t generation,
			      const cell_ip_packet *packets, size_t count,
			      IOBufferMemoryDescriptor *buffer, vm_size_t offset, vm_size_t capacity)
{
	if (!buffer || !capacity || !cell_map_active(link, generation))
		return 0;
	auto *data = static_cast<uint8_t *>(buffer->getBytesNoCopy(offset, capacity));

	return cell_map_encode(link, generation, packets, count, data, capacity);
}

size_t cell_map_decode_buffer(const cell_link *link, uint64_t generation,
			      IOBufferMemoryDescriptor *buffer, vm_size_t offset, vm_size_t bytes,
			      cell_ip_packet *packets, size_t slots)
{
	if (!buffer || !bytes || !cell_map_active(link, generation))
		return 0;
	auto *data = static_cast<const uint8_t *>(buffer->getBytesNoCopy(offset, bytes));

	return cell_map_decode(link, generation, data, bytes, packets, slots);
}
