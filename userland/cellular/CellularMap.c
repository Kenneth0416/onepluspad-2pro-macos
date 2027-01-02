/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Cellular.h"
#include "CellularWda.h"

/* Linux v6.18 include/linux/if_rmnet.h:10-23,52-73 and rmnet_map_data.c:
 * 243-253,303-314,356-383. OnePlusOSS SM8750 (sun) datarmnet/core/
 * rmnet_map.h:49-53,73-92. MAP length excludes both headers, includes pad.
 * Only type 2 without a following extension is supported. */
enum { MAP_PAD_MASK = 0x3f, MAP_NEXT = 0x40, V5_CSUM = 2 << 1, V5_VALID = 0x80 };

static uint16_t be16(const uint8_t *p)
{
	return (uint16_t)p[0] << 8 | p[1];
}

static size_t padded(const struct cell_map_limit *limit, size_t length)
{
	return limit->padding == CELL_MAP_ALIGN4 ? (length + 3) & ~(size_t)3 : length;
}

static int valid_limit(const struct cell_map_limit *limit, size_t mtu, size_t header)
{
	size_t payload = padded(limit, mtu);

	return (limit->padding == CELL_MAP_NO_PAD || limit->padding == CELL_MAP_ALIGN4) &&
	       limit->packets && payload <= UINT16_MAX && limit->bytes >= header + payload;
}

static int matches(const struct cell_link *link, const struct cell_map_route *r)
{
	const QcomQrtr *q = &link->router;

	return q->hello_received && q->remote_node != QCOM_QRTR_NODE_BROADCAST &&
	       link->remote[CELL_WDS] &&
	       r->local_node == q->local_node && r->client_port == link->first_port + CELL_WDS &&
	       r->peer_node == q->remote_node && r->server_port == link->remote[CELL_WDS] &&
	       r->wds_instance == link->instances[CELL_WDS] &&
	       cell_bearer_state(&link->status) == CELL_BEARER_READY;
}

static int bind_map(struct cell_link *link, const struct cell_map_route *r)
{
	if (!link || !r || link->map.exclusive || !cell_mux_map_allowed(link, r))
		return -1;
	struct cell_map_route confirmed = *r;

	if (link->status.source[CELL_WDS_SETTINGS] != CELL_OFFLINE) {
		const struct cell_ip_settings *ip = cell_wds_current(link, r->generation);

		if (!ip || (r->families && r->families != (uint32_t)ip->family) ||
		    (r->mtu && r->mtu != ip->mtu))
			return -1;
		confirmed.mtu = ip->mtu;
		confirmed.families = ip->family;
		r = &confirmed;
	} else if (r->generation <= link->map.generation) {
		return -1;
	}
	/* Linux v6.18 ipa_endpoint.c:842-854 expects unpadded TX for IPA.
	 * A provider may still request receive-side alignment. */
	size_t header = cell_map_header_size(r->format);
	if (!header || (r->format == CELL_MAP_CSUM_V5 && r->tx.padding != CELL_MAP_NO_PAD) ||
	    r->exclusive != 1 || !r->mux_id || r->mux_id > 254 ||
	    !r->families || (r->families & ~(CELL_MAP_IPV4 | CELL_MAP_IPV6)) ||
	    !cell_map_valid_mtu(r->families, r->mtu) ||
	    !valid_limit(&r->rx, r->mtu, header) || !valid_limit(&r->tx, r->mtu, header) ||
	    !matches(link, r))
		return -1;
	link->map = *r;
	link->status.data_families = r->families;
	if (link->mux.phase == CELL_MUX_READY)
		link->wda->bound = 1;
	return 0;
}

/* Keep v5 behind the endpoint-specific WDA path even for an already
 * established bearer without a locally negotiated WDS MUX binding. */
int cell_map_bind(struct cell_link *link, const struct cell_map_route *r)
{
	return r && r->format == CELL_MAP_PLAIN_V1 ? bind_map(link, r) : -1;
}

int cell_wda_bind_map(struct cell_wda *w, struct cell_wda_endpoint ep, const struct cell_map_route *r)
{
	cell_wda_sync(w);
	if (!r || !cell_wda_matches_format(w, r->format) || !w->link || w->link->wda != w ||
	    !w->server || w->bound || ep.type != w->endpoint.type ||
	    ep.interface_number != w->endpoint.interface_number ||
	    r->generation != w->generation || !cell_wds_current(w->link, w->generation) ||
	    r->rx.bytes < w->rx_bytes || r->rx.packets < w->rx_packets)
		return -1;
	struct cell_map_route route = *r;

	/* RX must accommodate the entire negotiated aggregate. TX can use a
	 * smaller provider-owned window. Padding and MUX are not inferred. */
	route.rx.bytes = w->rx_bytes;
	route.rx.packets = w->rx_packets;
	if (route.tx.bytes > w->tx_bytes)
		route.tx.bytes = w->tx_bytes;
	if (route.tx.packets > w->tx_packets)
		route.tx.packets = w->tx_packets;
	if (bind_map(w->link, &route))
		return -1;
	w->bound = 1;
	return 0;
}

void cell_map_unbind(struct cell_link *link, uint64_t generation)
{
	if (!link || link->map.generation != generation)
		return;
	link->map.exclusive = 0;
	link->status.data_families = 0;
	if (link->waiting[CELL_WDS_SETTINGS] || link->status.source[CELL_WDS_SETTINGS] == CELL_VALID) {
		link->waiting[CELL_WDS_SETTINGS] = 0;
		link->status.source[CELL_WDS_SETTINGS] = CELL_STALE;
		link->settings = (struct cell_ip_settings){ 0 };
	}
	if (link->sink) {
		struct cell_map_sink *sink = link->sink;

		link->sink = NULL;
		sink->cancel(sink, generation);
	}
}

int cell_map_active(const struct cell_link *link, uint64_t generation)
{
	if (!link || !link->map.exclusive || link->map.generation != generation || !matches(link, &link->map))
		return 0;
	if (link->map.format == CELL_MAP_PLAIN_V1)
		return 1;
	const struct cell_wda *w = link->wda;

	return link->map.format == CELL_MAP_CSUM_V5 && cell_wda_matches_format(w, link->map.format) &&
	       w->bound && w->link == link && w->generation == generation && w->server &&
	       w->node == link->router.remote_node && cell_wds_current(link, generation) &&
	       cell_mux_map_allowed(link, &link->map);
}

/* RFC 791 §3.1 and RFC 8200 §3. Leave transport and checksum handling to IP. */
static int valid_ip(const struct cell_map_route *r, const uint8_t *data, size_t bytes)
{
	if (!data || bytes < 20 || bytes > r->mtu)
		return 0;
	if (data[0] >> 4 == 4) {
		unsigned header = 4u * (data[0] & 15);

		return (r->families & CELL_MAP_IPV4) && header >= 20 &&
		       header <= bytes && be16(data + 2) == bytes;
	}
	return (r->families & CELL_MAP_IPV6) && data[0] >> 4 == 6 &&
	       bytes >= 40 && be16(data + 4) == bytes - 40;
}

static int overlap(const void *a, size_t an, const void *b, size_t bn)
{
	uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;

	return x < y ? y - x < an : x - y < bn;
}

size_t cell_map_encode(const struct cell_link *link, uint64_t generation,
		       const struct cell_ip_packet *packets, size_t count,
		       uint8_t *output, size_t capacity)
{
	if (!cell_map_active(link, generation) || !output || !packets || !count ||
	    count > SIZE_MAX / sizeof *packets)
		return 0;
	const struct cell_map_route *r = &link->map;
	size_t header = cell_map_header_size(r->format);
	size_t room = capacity < r->tx.bytes ? capacity : r->tx.bytes;
	size_t bytes = 0;

	if (count > r->tx.packets || overlap(output, room, packets, count * sizeof *packets))
		return 0;
	/* Refuse even a bad final packet before writing a byte of the batch. */
	for (size_t i = 0; i < count; i++) {
		const struct cell_ip_packet *p = packets + i;

		if (!valid_ip(r, p->data, p->length) || overlap(output, room, p->data, p->length))
			return 0;
		size_t frame = header + padded(&r->tx, p->length);

		if (frame > room - bytes)
			return 0;
		bytes += frame;
	}
	for (size_t i = 0; i < count; i++) {
		const struct cell_ip_packet *p = packets + i;
		size_t payload = padded(&r->tx, p->length);

		output[0] = (uint8_t)(payload - p->length);
		output[1] = (uint8_t)r->mux_id;
		output[2] = (uint8_t)(payload >> 8);
		output[3] = (uint8_t)payload;
		if (r->format == CELL_MAP_CSUM_V5) {
			output[0] |= MAP_NEXT;
			output[4] = V5_CSUM;
			output[5] = output[6] = output[7] = 0; /* no checksum request */
		}
		__builtin_memcpy(output + header, p->data, p->length);
		__builtin_memset(output + header + p->length, 0, payload - p->length);
		output += header + payload;
	}
	return bytes;
}

static size_t validate(const struct cell_link *link, uint64_t generation,
		       const uint8_t *input, size_t bytes, int tx)
{
	if (!cell_map_active(link, generation) || !input || !bytes)
		return 0;
	const struct cell_map_route *r = &link->map;
	const struct cell_map_limit *limit = tx ? &r->tx : &r->rx;

	if (bytes > limit->bytes)
		return 0;
	size_t header = cell_map_header_size(r->format);
	unsigned next = r->format == CELL_MAP_CSUM_V5 ? MAP_NEXT : 0;
	unsigned allowed = tx ? 0 : V5_VALID;
	size_t count = 0;

	for (size_t offset = 0; offset < bytes; count++) {
		const uint8_t *p = input + offset;

		if (count >= limit->packets || bytes - offset < header ||
		    (p[0] & ~MAP_PAD_MASK) != next || p[1] != r->mux_id)
			return 0;
		/* Ignore RX validity, never request TX offload. Reject coalescing,
		 * segmentation, chained headers, priority and reserved fields. */
		if (next && (p[4] != V5_CSUM || (p[5] & ~allowed) || p[6] || p[7]))
			return 0;
		size_t payload = be16(p + 2), pad = p[0] & MAP_PAD_MASK;

		if (payload > bytes - offset - header || payload <= pad ||
		    padded(limit, payload - pad) != payload ||
		    !valid_ip(r, p + header, payload - pad))
			return 0;
		/* Only submit padding initialized by the TX encoder. */
		for (size_t i = 0; tx && i < pad; i++)
			if (p[header + payload - pad + i])
				return 0;
		offset += header + payload;
	}
	return count;
}

int cell_map_validate_tx(const struct cell_link *link, uint64_t generation,
			 const uint8_t *input, size_t bytes)
{
	return validate(link, generation, input, bytes, 1) != 0;
}

size_t cell_map_decode(const struct cell_link *link, uint64_t generation,
		       const uint8_t *input, size_t bytes,
		       struct cell_ip_packet *packets, size_t slots)
{
	if (!packets || !slots)
		return 0;
	size_t count = validate(link, generation, input, bytes, 0);

	/* Borrow only fully validated views, never the header or padding. */
	if (!count || count > slots || count > SIZE_MAX / sizeof *packets ||
	    overlap(input, bytes, packets, count * sizeof *packets))
		return 0;
	size_t header = cell_map_header_size(link->map.format);
	for (size_t i = 0; i < count; i++) {
		size_t payload = be16(input + 2);

		packets[i] = (struct cell_ip_packet){ input + header, payload - (input[0] & MAP_PAD_MASK) };
		input += header + payload;
	}
	return count;
}
