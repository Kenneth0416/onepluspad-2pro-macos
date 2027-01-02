/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Cellular.h"
#include "CellularWda.h"

/* Linux v6.18 rmnet.rst:30-54,183-194, include/linux/if_rmnet.h:10-23.
 * A plain header has just a 6-bit pad count, MUX and BE16 padded length. */
enum { MAP_HEADER = 4, MAP_PAD_MASK = 0x3f };

static uint16_t be16(const uint8_t *p)
{
	return (uint16_t)p[0] << 8 | p[1];
}

static size_t padded(const struct cell_map_limit *limit, size_t length)
{
	return limit->padding == CELL_MAP_ALIGN4 ? (length + 3) & ~(size_t)3 : length;
}

static int valid_limit(const struct cell_map_limit *limit, size_t mtu)
{
	size_t payload = padded(limit, mtu);

	return (limit->padding == CELL_MAP_NO_PAD || limit->padding == CELL_MAP_ALIGN4) &&
	       limit->packets && payload <= UINT16_MAX && limit->bytes >= MAP_HEADER + payload;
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

int cell_map_bind(struct cell_link *link, const struct cell_map_route *r)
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
	/* libqmi qmi-device.h:862-887. */
	if (r->exclusive != 1 || r->format != CELL_MAP_PLAIN_V1 || !r->mux_id || r->mux_id > 254 ||
	    !r->families || (r->families & ~(CELL_MAP_IPV4 | CELL_MAP_IPV6)) ||
	    !cell_map_valid_mtu(r->families, r->mtu) ||
	    !valid_limit(&r->rx, r->mtu) || !valid_limit(&r->tx, r->mtu) || !matches(link, r))
		return -1;
	link->map = *r;
	link->status.data_families = r->families;
	if (link->mux.phase == CELL_MUX_READY)
		link->wda->bound = 1;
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
	return link && link->map.exclusive && link->map.generation == generation && matches(link, &link->map);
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
	size_t room = capacity < r->tx.bytes ? capacity : r->tx.bytes;
	size_t bytes = 0;

	if (count > r->tx.packets || overlap(output, room, packets, count * sizeof *packets))
		return 0;
	/* Refuse even a bad final packet before writing a byte of the batch. */
	for (size_t i = 0; i < count; i++) {
		const struct cell_ip_packet *p = packets + i;

		if (!valid_ip(r, p->data, p->length) || overlap(output, room, p->data, p->length))
			return 0;
		size_t frame = MAP_HEADER + padded(&r->tx, p->length);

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
		__builtin_memcpy(output + MAP_HEADER, p->data, p->length);
		__builtin_memset(output + MAP_HEADER + p->length, 0, payload - p->length);
		output += MAP_HEADER + payload;
	}
	return bytes;
}

size_t cell_map_decode(const struct cell_link *link, uint64_t generation,
		       const uint8_t *input, size_t bytes,
		       struct cell_ip_packet *packets, size_t slots)
{
	if (!cell_map_active(link, generation) || !input || !packets || !bytes ||
	    bytes > link->map.rx.bytes)
		return 0;
	const struct cell_map_route *r = &link->map;
	size_t count = 0;

	for (size_t offset = 0; offset < bytes; count++) {
		const uint8_t *p = input + offset;

		if (count >= slots || count >= r->rx.packets || bytes - offset < MAP_HEADER ||
		    (p[0] & ~MAP_PAD_MASK) || p[1] != r->mux_id)
			return 0;
		size_t payload = be16(p + 2);

		if (payload > bytes - offset - MAP_HEADER || payload <= p[0] ||
		    padded(&r->rx, payload - p[0]) != payload ||
		    !valid_ip(r, p + MAP_HEADER, payload - p[0]))
			return 0;
		offset += MAP_HEADER + payload;
	}
	/* Borrow only fully validated views, never the header or padding. */
	if (count > SIZE_MAX / sizeof *packets || overlap(input, bytes, packets, count * sizeof *packets))
		return 0;
	for (size_t i = 0; i < count; i++) {
		size_t payload = be16(input + 2);

		packets[i] = (struct cell_ip_packet){ input + MAP_HEADER, payload - input[0] };
		input += MAP_HEADER + payload;
	}
	return count;
}
