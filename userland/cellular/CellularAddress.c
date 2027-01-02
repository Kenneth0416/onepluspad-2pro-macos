/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularAddress.h"
#include <errno.h>
#include <ifaddrs.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <netinet/in.h>
#include <netinet6/in6_var.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <unistd.h>

/* XNU bsd/net/if.h:381 and bsd/netinet6/in6_var.h:385-410,631-645.
 * A provider-owned rmnet ifnet carries just one WDS address family. */
static int inspect(const struct cell_address *a, int adding)
{
	if (!a || !a->index || !a->ip.generation || strncmp(a->name, "rmnet", 5) ||
	    !a->name[5] || !memchr(a->name, 0, sizeof a->name))
		return EINVAL;
	for (size_t i = 5; a->name[i]; i++)
		if (a->name[i] < '0' || a->name[i] > '9')
			return EINVAL;
	if (if_nametoindex(a->name) != a->index)
		return ENXIO;
	struct ifaddrs *list;
	if (getifaddrs(&list))
		return errno;
	int found = 0, match = 0, conflict = 0;
	for (const struct ifaddrs *i = list; i; i = i->ifa_next) {
		const struct sockaddr *sa = i->ifa_addr;
		if (!sa || !i->ifa_name || strcmp(i->ifa_name, a->name))
			continue;
		if (sa->sa_family == AF_LINK) {
			const struct sockaddr_dl *dl = (const struct sockaddr_dl *)sa;
			found = dl->sdl_index == a->index && dl->sdl_type == IFT_CELLULAR &&
				(i->ifa_flags & (IFF_POINTOPOINT | IFF_LOOPBACK)) == IFF_POINTOPOINT;
		} else if (sa->sa_family == AF_INET) {
			const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
			if (a->ip.family == CELL_MAP_IPV4 && !memcmp(&in->sin_addr, a->ip.address, 4))
				match = 1;
			else
				conflict = 1;
		} else if (sa->sa_family == AF_INET6) {
			const struct sockaddr_in6 *in = (const struct sockaddr_in6 *)sa;
			if (a->ip.family == CELL_MAP_IPV6 && !memcmp(&in->sin6_addr, a->ip.address, 16))
				match = 1;
			else if (!IN6_IS_ADDR_LINKLOCAL(&in->sin6_addr))
				conflict = 1;
		}
	}
	freeifaddrs(list);
	if (!found)
		return ENXIO;
	if (adding)
		return match || conflict ? EEXIST : 0;
	return match ? 0 : EADDRNOTAVAIL;
}

static void prefix(uint8_t *mask, unsigned bits)
{
	for (unsigned i = 0; i < bits; i++)
		mask[i / 8] |= 0x80u >> (i % 8);
}

static int ipv4(int fd, const struct cell_address *a, int remove)
{
	struct sockaddr_in local = { .sin_len = sizeof local, .sin_family = AF_INET };
	memcpy(&local.sin_addr, a->ip.address, 4);
	if (remove) {
		struct ifreq req = { 0 };
		memcpy(req.ifr_name, a->name, sizeof a->name);
		memcpy(&req.ifr_addr, &local, sizeof local);
		return ioctl(fd, SIOCDIFADDR, &req) ? errno : 0;
	}
	struct ifaliasreq add = { 0 };
	struct sockaddr_in mask = { .sin_len = sizeof mask, .sin_family = AF_INET };
	struct sockaddr_in peer = { .sin_len = sizeof peer, .sin_family = AF_INET };
	memcpy(add.ifra_name, a->name, sizeof a->name);
	memcpy(&add.ifra_addr, &local, sizeof local);
	prefix((uint8_t *)&mask.sin_addr, a->ip.prefix);
	memcpy(&add.ifra_mask, &mask, sizeof mask);
	if (a->ip.has_gateway) {
		memcpy(&peer.sin_addr, a->ip.gateway, 4);
		memcpy(&add.ifra_broadaddr, &peer, sizeof peer);
	}
	return ioctl(fd, SIOCAIFADDR, &add) ? errno : 0;
}

static int ipv6(int fd, const struct cell_address *a, int command)
{
	struct sockaddr_in6 local = { .sin6_len = sizeof local, .sin6_family = AF_INET6 };
	memcpy(&local.sin6_addr, a->ip.address, 16);
	if (command <= 0) {
		struct in6_ifreq req = { 0 };
		memcpy(req.ifr_name, a->name, sizeof a->name);
		req.ifr_ifru.ifru_addr = local;
		if (command < 0)
			return ioctl(fd, SIOCDIFADDR_IN6, &req) ? errno : 0;
		if (ioctl(fd, SIOCGIFAFLAG_IN6, &req))
			return errno;
		int flags = req.ifr_ifru.ifru_flags6;
		if (flags & (IN6_IFF_DUPLICATED | IN6_IFF_DETACHED))
			return EADDRNOTAVAIL;
		return flags & IN6_IFF_TENTATIVE ? EAGAIN : 0;
	}
	struct in6_aliasreq add = { 0 };
	memcpy(add.ifra_name, a->name, sizeof a->name);
	add.ifra_addr = local;
	add.ifra_prefixmask.sin6_len = sizeof local;
	add.ifra_prefixmask.sin6_family = AF_INET6;
	prefix(add.ifra_prefixmask.sin6_addr.s6_addr, a->ip.prefix);
	/* XNU in6.c:2527 rejects explicit peers for non-host prefixes.
	 * The gateway is still published in the scoped service dictionary. */
	if (a->ip.has_gateway && a->ip.prefix == 128) {
		add.ifra_dstaddr = local;
		memcpy(&add.ifra_dstaddr.sin6_addr, a->ip.gateway, 16);
		if (IN6_IS_ADDR_LINKLOCAL(&add.ifra_dstaddr.sin6_addr))
			add.ifra_dstaddr.sin6_scope_id = a->index;
	}
	/* RFC 4862 section 5.5.3. The WDS generation owns this address. */
	add.ifra_lifetime.ia6t_vltime = add.ifra_lifetime.ia6t_pltime = UINT32_MAX;
	return ioctl(fd, SIOCAIFADDR_IN6, &add) ? errno : 0;
}

static int perform(const struct cell_address *a, int command)
{
	int error = inspect(a, command > 0);
	if (error)
		return error;
	int v6 = a->ip.family == CELL_MAP_IPV6;
	int fd = socket(v6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return errno;
	struct ifreq check = { 0 };
	memcpy(check.ifr_name, a->name, sizeof a->name);
	if (if_nametoindex(a->name) != a->index)
		error = ENXIO;
	else if (command >= 0 && ioctl(fd, SIOCGIFMTU, &check))
		error = errno;
	else if (command >= 0 && (uint32_t)check.ifr_mtu != a->ip.mtu)
		error = EMSGSIZE;
	else if (v6)
		error = ipv6(fd, a, command);
	else if (command)
		error = ipv4(fd, a, command < 0);
	close(fd);
	return error;
}

int cell_address_add(struct cell_address *a, unsigned index, const struct cell_ip_settings *ip)
{
	if (!a || a->index || !index || !ip || !ip->generation ||
	    (ip->family != CELL_MAP_IPV4 && ip->family != CELL_MAP_IPV6) ||
	    ip->prefix > (ip->family == CELL_MAP_IPV4 ? 32 : 128) || !cell_map_valid_mtu(ip->family, ip->mtu))
		return EINVAL;
	struct cell_address next = { .ip = *ip, .index = index };
	if (!if_indextoname(index, next.name))
		return ENXIO;
	int error = perform(&next, 1);
	if (!error)
		*a = next;
	return error;
}

int cell_address_ready(const struct cell_address *a, uint64_t generation)
{
	if (!a || !generation || a->ip.generation != generation)
		return EINVAL;
	return perform(a, 0);
}

int cell_address_remove(struct cell_address *a, uint64_t generation)
{
	if (!a || !generation || a->ip.generation != generation)
		return EINVAL;
	int error = perform(a, -1);
	if (!error || error == ENXIO || error == EADDRNOTAVAIL)
		*a = (struct cell_address){ 0 };
	return error;
}
