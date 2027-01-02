/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_MAP_H
#define SM8750_CELLULAR_MAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct cell_link;

/* One optional sink per exclusive MAP endpoint. Called once after revocation
 * on the serialized owner thread, including link loss. Never reenter. */
struct cell_map_sink {
	void (*cancel)(struct cell_map_sink *sink, uint64_t generation);
};

/* Provider choices, not modem control values. Zero means unconfirmed. */
enum cell_map_format { CELL_MAP_PLAIN_V1 = 1, CELL_MAP_CSUM_V5 = 5 };
enum cell_map_padding { CELL_MAP_NO_PAD = 1, CELL_MAP_ALIGN4 };
enum cell_map_family { CELL_MAP_IPV4 = 1, CELL_MAP_IPV6 = 2 };

static inline uint32_t cell_map_header_size(enum cell_map_format format)
{
	return format == CELL_MAP_CSUM_V5 ? 8u : format == CELL_MAP_PLAIN_V1 ? 4u : 0u;
}

struct cell_map_limit {
	uint32_t bytes, packets; /* bytes include all MAP headers and padding */
	enum cell_map_padding padding;
};

/* The provider owns one configured, exclusive data endpoint and the exact
 * WDS client below. A fresh increasing generation labels its queued work. */
struct cell_map_route {
	uint64_t generation;
	uint32_t local_node, client_port, peer_node, server_port, wds_instance;
	uint32_t mux_id, mtu, families, exclusive;
	enum cell_map_format format;
	struct cell_map_limit rx, tx;
};

struct cell_ip_packet {
	const uint8_t *data;
	size_t length;
};

/* RFC 791 §3.2, RFC 8200 §5 and the 16-bit MAP data length. */
static inline int cell_map_valid_mtu(uint32_t families, uint32_t mtu)
{
	return mtu <= UINT16_MAX && mtu >= (families & CELL_MAP_IPV6 ? 1280u : 68u);
}

/* Serialize with cell_receive. Drain the previous endpoint before rebinding.
 * Zero families or MTU means use the confirmed WDS value for this generation.
 * Direct binding is plain v1 only. Use cell_wda_bind_map for a confirmed
 * v5 checksum-header endpoint with unpadded TX and no coalescing or TSO. */
int cell_map_bind(struct cell_link *link, const struct cell_map_route *route);
void cell_map_unbind(struct cell_link *link, uint64_t generation);
int cell_map_active(const struct cell_link *link, uint64_t generation);

/* Complete transfers only. Keep input immutable and output separate. Encode
 * returns bytes, decode returns borrowed packet views (count). Zero rejects
 * the whole transfer. Supply complete IP checksums. No RX view certifies
 * a checksum. Recheck generation before submitting deferred work. */
size_t cell_map_encode(const struct cell_link *link, uint64_t generation,
		       const struct cell_ip_packet *packets, size_t count,
		       uint8_t *output, size_t capacity);
/* Validate a complete, immutable TX transfer immediately before submission.
 * Returns 1 for valid framing and IP lengths. Does not verify checksums. */
int cell_map_validate_tx(const struct cell_link *link, uint64_t generation,
			 const uint8_t *input, size_t bytes);
size_t cell_map_decode(const struct cell_link *link, uint64_t generation,
		       const uint8_t *input, size_t bytes,
		       struct cell_ip_packet *packets, size_t slots);

#ifdef __cplusplus
}
#endif
#endif
