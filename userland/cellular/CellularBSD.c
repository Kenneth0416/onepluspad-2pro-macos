/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularBSD.h"
#include "Cellular.h"
#include <sys/errno.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include <net/if.h>
#include <net/if_types.h>
#include <netinet/in.h>

/* Only a raw, non-offloaded interface provided by its own controller.
 * Keep registration, protocol plumbing and configuration with that owner. */
static int usable(const struct cell_bsd_provider *p, const struct cell_ip_settings *ip)
{
	ifnet_t ifp = p->interface;

	return ifp && p->owner && ifnet_softc(ifp) == p->owner &&
	       ifnet_family(ifp) == IFNET_FAMILY_CELLULAR && ifnet_type(ifp) == IFT_CELLULAR &&
	       (ifnet_flags(ifp) & (IFF_UP | IFF_RUNNING | IFF_LOOPBACK)) == (IFF_UP | IFF_RUNNING) &&
	       !ifnet_hdrlen(ifp) && !ifnet_addrlen(ifp) && !ifnet_offload(ifp) && ifnet_mtu(ifp) == ip->mtu;
}

/* XNU kpi_interface.c:2050-2065 allocates with Z_WAITOK. Never do this
 * in an ifnet output callback. Only check this provider's WDS address. */
static errno_t address(ifnet_t ifp, const struct cell_ip_settings *ip)
{
	sa_family_t family = ip->family == CELL_MAP_IPV4 ? AF_INET : AF_INET6;
	ifaddr_t *list = NULL;
	errno_t error = ifnet_get_address_list_family(ifp, &list, family);

	if (error)
		return error;
	if (!list)
		return EADDRNOTAVAIL;
	error = EADDRNOTAVAIL;
	for (size_t i = 0; list[i]; i++) {
		union {
			struct sockaddr sa;
			struct sockaddr_in v4;
			struct sockaddr_in6 v6;
		} a = { 0 };

		if (ifaddr_address(list[i], &a.sa, sizeof a) || a.sa.sa_family != family)
			continue;
		if (family == AF_INET) {
			if (a.sa.sa_len != sizeof a.v4 || __builtin_memcmp(&a.v4.sin_addr, ip->address, 4))
				continue;
		} else if (a.sa.sa_len != sizeof a.v6 || __builtin_memcmp(&a.v6.sin6_addr, ip->address, 16)) {
			continue;
		}
		error = 0;
		break;
	}
	ifnet_free_address_list(list);
	return error;
}

static void revoked(struct cell_map_sink *sink, uint64_t generation)
{
	struct cell_bsd_port *port = (struct cell_bsd_port *)sink;
	const struct cell_bsd_provider p = port->provider;

	*port = (struct cell_bsd_port){ 0 };
	p.cancel(p.owner, generation);
	(void)ifnet_release(p.interface);
}

errno_t cell_bsd_bind(struct cell_bsd_port *port, struct cell_link *link, uint64_t generation,
		      const struct cell_bsd_provider *p)
{
	if (!port || port->link || !p || !p->interface || !p->owner || !p->submit || !p->cancel ||
	    !p->views || !p->slots || p->slots > SIZE_MAX / sizeof *p->views || !p->storage)
		return EINVAL;
	uintptr_t views = (uintptr_t)p->views, storage = (uintptr_t)p->storage;

	if (views < storage ? storage - views < p->slots * sizeof *p->views : views - storage < p->bytes)
		return EINVAL;
	const struct cell_ip_settings *ip = cell_wds_current(link, generation);

	if (!ip || !cell_map_active(link, generation) || link->sink || link->map.mtu != ip->mtu ||
	    link->map.families != (uint32_t)ip->family || !usable(p, ip))
		return ENETDOWN;
	/* Room for at least one MTU, its encoded copy, MAP header and pad. */
	uint32_t overhead = cell_map_header_size(link->map.format);
	if (link->map.format == CELL_MAP_PLAIN_V1)
		overhead += 3;
	if (p->bytes < 2u * ip->mtu + overhead)
		return EMSGSIZE;
	errno_t error = ifnet_reference(p->interface);

	if (error)
		return error;
	error = address(p->interface, ip);
	if (error || !usable(p, ip)) {
		(void)ifnet_release(p->interface);
		return error ? error : ENETDOWN;
	}
	*port = (struct cell_bsd_port){ { revoked }, link, generation, *p };
	link->sink = &port->sink;
	return 0;
}

void cell_bsd_cancel(struct cell_bsd_port *port, uint64_t generation)
{
	if (port && port->link && port->generation == generation && port->link->sink == &port->sink)
		cell_map_unbind(port->link, generation);
}

static errno_t ready(struct cell_bsd_port *port, uint64_t generation)
{
	if (!port || !port->link || port->generation != generation || port->link->sink != &port->sink ||
	    !cell_map_active(port->link, generation))
		return ENETDOWN;
	const struct cell_ip_settings *ip = cell_wds_current(port->link, generation);

	if (!ip || !usable(&port->provider, ip)) {
		cell_bsd_cancel(port, generation);
		return ENETDOWN;
	}
	return 0;
}

errno_t cell_bsd_recheck(struct cell_bsd_port *port, uint64_t generation)
{
	errno_t error = ready(port, generation);

	if (!error)
		error = address(port->provider.interface, &port->link->settings);
	if (error)
		cell_bsd_cancel(port, generation);
	return error;
}

/* A list may contain segmented packets. Require fully checksummed IP,
 * with no out-of-band VLAN tag, segmentation request or trailing FCS. */
static errno_t copy_packet(mbuf_t m, uint8_t *out, size_t room, uint32_t mtu, size_t *length)
{
	mbuf_csum_request_flags_t csum;
	mbuf_tso_request_flags_t tso;
	uint32_t mss;
	uint16_t tag;

	if ((mbuf_flags(m) & (MBUF_PKTHDR | MBUF_HASFCS)) != MBUF_PKTHDR)
		return EINVAL;
	size_t bytes = mbuf_pkthdr_len(m);

	if (!bytes || bytes > mtu || bytes > room)
		return EMSGSIZE;
	if (mbuf_get_csum_requested(m, &csum, NULL) || csum ||
	    mbuf_get_tso_requested(m, &tso, &mss) || tso || mbuf_get_vlan_tag(m, &tag) != ENXIO)
		return ENOTSUP;
	size_t left = bytes;

	for (mbuf_t part = m; part; part = mbuf_next(part)) {
		size_t n = mbuf_len(part);

		if (n > left)
			return EINVAL;
		left -= n;
	}
	if (left)
		return EINVAL;
	*length = bytes;
	return mbuf_copydata(m, 0, bytes, out);
}

errno_t cell_bsd_output(struct cell_bsd_port *port, uint64_t generation, ifnet_t ifp, mbuf_t packets)
{
	if (!packets)
		return EINVAL;
	errno_t error = ready(port, generation);

	if (error || port->provider.interface != ifp) {
		mbuf_freem_list(packets);
		return ENETDOWN;
	}
	const struct cell_bsd_provider *p = &port->provider;
	const struct cell_map_route *route = &port->link->map;
	size_t count = 0, used = 0, encoded = 0;

	for (mbuf_t m = packets; m; m = mbuf_nextpkt(m)) {
		if (count >= p->slots || count >= route->tx.packets || used >= route->tx.bytes) {
			error = EMSGSIZE;
			break;
		}
		size_t length = 0;
		uint8_t *dst = p->storage + used;

		error = copy_packet(m, dst, p->bytes - used, route->mtu, &length);
		used += length;
		if (error)
			break;
		p->views[count++] = (struct cell_ip_packet){ dst, length };
	}
	/* kpi_interface.h:314-324 transfers the entire list to the driver. */
	mbuf_freem_list(packets);
	if (!error) {
		encoded = cell_map_encode(port->link, generation, p->views, count, p->storage + used, p->bytes - used);
		if (!encoded)
			error = EINVAL;
		else if (!usable(p, &port->link->settings))
			error = ENETDOWN;
		else
			error = p->submit(p->owner, generation, p->storage + used, encoded);
	}
	__builtin_memset(p->storage, 0, used + encoded);
	__builtin_memset(p->views, 0, count * sizeof *p->views);
	if (error == ENETDOWN || error == ENXIO)
		cell_bsd_cancel(port, generation);
	/* Only the provider knows which submissions have completed. */
	return error;
}

/* Fresh packet segments may have zero lengths. Size *each* segment
 * before copyback, which would otherwise skip all but the final one
 * (XNU kpi_mbuf.c:1550-1563). Never publish a partially filled packet. */
static errno_t fill(mbuf_t packet, const struct cell_ip_packet *ip, ifnet_t ifp)
{
	size_t left = ip->length;

	for (mbuf_t m = packet; m; m = mbuf_next(m)) {
		size_t room = mbuf_len(m) + mbuf_trailingspace(m);
		size_t n = room < left ? room : left;

		mbuf_setlen(m, n);
		left -= n;
	}
	if (left)
		return ENOBUFS;
	errno_t error = mbuf_copyback(packet, 0, ip->length, ip->data, MBUF_DONTWAIT);

	if (error)
		return error;
	/* A MAPv5 valid bit is not an XNU checksum assertion. Leave the
	 * fresh mbuf's checksum flags clear so the stack verifies the IP data. */
	mbuf_pkthdr_setlen(packet, ip->length);
	return mbuf_pkthdr_setrcvif(packet, ifp);
}

errno_t cell_bsd_input(struct cell_bsd_port *port, uint64_t generation, const uint8_t *map, size_t bytes)
{
	errno_t error = ready(port, generation);

	if (error)
		return error;
	const struct cell_bsd_provider *p = &port->provider;
	size_t count = cell_map_decode(port->link, generation, map, bytes, p->views, p->slots);
	struct ifnet_stat_increment_param stats = { 0 };
	mbuf_t head = NULL, last = NULL;

	if (!count)
		return EINVAL;
	for (size_t i = 0; i < count; i++) {
		const struct cell_ip_packet *ip = &p->views[i];
		mbuf_t m = NULL;

		error = mbuf_allocpacket(MBUF_DONTWAIT, ip->length, NULL, &m);
		if (error)
			break;
		if (last)
			mbuf_setnextpkt(last, m);
		else
			head = m;
		last = m;
		error = fill(m, ip, p->interface);
		if (error)
			break;
		stats.packets_in++;
		stats.bytes_in += (uint32_t)ip->length;
	}
	__builtin_memset(p->views, 0, count * sizeof *p->views);
	if (!error)
		error = ready(port, generation);
	if (error) {
		if (head)
			mbuf_freem_list(head);
		return error;
	}
	/* XNU dlil.c:2051-2102 consumes the list even on error. A detached
	 * interface yields EINVAL for a valid, nonempty input list. */
	error = ifnet_input(p->interface, head, &stats);
	if (error == EINVAL || error == ENETDOWN || error == ENXIO)
		cell_bsd_cancel(port, generation);
	return error;
}
