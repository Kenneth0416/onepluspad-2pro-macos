/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularInterface.h"
#include "Cellular.h"
#include <sys/errno.h>
#include <sys/kpi_mbuf.h>
#include <sys/sockio.h>
#include <net/kpi_interface.h>
#include <net/kpi_protocol.h>
#include <net/if.h>
#include <net/if_types.h>
#include <netinet/in.h>

/* XNU bsd/net/kpi_interface.c:125-189 and if_utun.c:3264-3328. Unlike
 * utun, the raw IP link has no family header. DLIL owns the mbuf on input. */
static errno_t demux(ifnet_t ifp, mbuf_t packet, char *header, protocol_family_t *out)
{
	const struct cell_interface *nic = ifnet_softc(ifp);
	uint8_t v;
	(void)header;
	if (!nic || !out || mbuf_copydata(packet, 0, 1, &v))
		return EINVAL;
	if ((nic->family == PF_INET && v >> 4 != 4) || (nic->family == PF_INET6 && v >> 4 != 6))
		return EAFNOSUPPORT;
	*out = nic->family;
	return 0;
}

static errno_t add_proto(ifnet_t ifp, protocol_family_t family, const struct ifnet_demux_desc *desc,
			  u_int32_t count)
{
	const struct cell_interface *nic = ifnet_softc(ifp);
	(void)desc;
	(void)count;
	return nic && nic->family == family ? 0 : EAFNOSUPPORT;
}

static errno_t del_proto(ifnet_t ifp, protocol_family_t family)
{
	(void)ifp;
	(void)family;
	return 0;
}

static errno_t input(ifnet_t ifp, protocol_family_t family, mbuf_t packet, char *header)
{
	(void)ifp;
	(void)header;
	if (proto_input(family, packet))
		mbuf_freem(packet);
	return 0;
}

static errno_t pre_output(ifnet_t ifp, protocol_family_t family, mbuf_t *packet,
			  const struct sockaddr *destination, void *route, char *type, char *address)
{
	const struct cell_interface *nic = ifnet_softc(ifp);
	(void)packet;
	(void)destination;
	(void)route;
	(void)type;
	(void)address;
	return nic && nic->family == family ? 0 : EAFNOSUPPORT;
}

static errno_t output(ifnet_t ifp, mbuf_t packets)
{
	struct cell_interface *nic = ifnet_softc(ifp);
	errno_t error = ENETDOWN;

	if (nic && __atomic_load_n(&nic->active, __ATOMIC_ACQUIRE))
		error = nic->ops.queue_output(nic->ops.context, nic->generation, packets);
	if (error)
		mbuf_freem_list(packets);
	return error;
}

static errno_t control(ifnet_t ifp, unsigned long command, void *data)
{
	const struct cell_interface *nic = ifnet_softc(ifp);
	if (command == SIOCSIFFLAGS)
		return 0;
	if (command == SIOCSIFMTU && nic && data)
		return (uint32_t)((struct ifreq *)data)->ifr_mtu == nic->mtu ? 0 : EINVAL;
	return EOPNOTSUPP;
}

static void detached(ifnet_t ifp)
{
	struct cell_interface *nic = ifnet_softc(ifp);
	__atomic_store_n(&nic->active, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&nic->detached, 1, __ATOMIC_RELEASE);
	nic->ops.detached(nic->ops.context, nic->generation);
}

static void cancel(void *context, uint64_t generation)
{
	struct cell_interface *nic = context;
	__atomic_store_n(&nic->active, 0, __ATOMIC_RELEASE);
	cell_ipa_stop(&nic->ipa, generation);
	nic->ops.cancel(nic->ops.context, generation);
}

static errno_t submit(void *context, uint64_t generation, const uint8_t *bytes, size_t length)
{
	struct cell_interface *nic = context;
	if (nic->ipa.running) {
		switch (cell_ipa_submit(&nic->ipa, generation, bytes, length)) {
		case CELL_IPA_OK: return 0;
		case CELL_IPA_FULL: return ENOBUFS;
		case CELL_IPA_DROPPED: return EINVAL;
		default: return ENETDOWN;
		}
	}
	return nic->ops.submit ? nic->ops.submit(nic->ops.context, generation, bytes, length) : ENETDOWN;
}

errno_t cell_interface_attach(struct cell_interface *nic, struct cell_link *link, uint64_t generation,
			      uint32_t unit, const struct cell_interface_ops *ops)
{
	const struct cell_ip_settings *ip = cell_wds_current(link, generation);
	if (!nic || nic->link || !ops || !ops->context || !ops->queue_output ||
	    !ops->cancel || !ops->detached || !ip || !cell_map_active(link, generation) || link->sink ||
	    link->map.families != (uint32_t)ip->family || link->map.mtu != ip->mtu)
		return EINVAL;

	struct ifnet_init_params params = {
		.name = "rmnet", .unit = unit, .family = IFNET_FAMILY_CELLULAR, .type = IFT_CELLULAR,
		.output = output, .demux = demux, .add_proto = add_proto, .del_proto = del_proto,
		.softc = nic, .ioctl = control, .detach = detached
	};
	*nic = (struct cell_interface){ .ops = *ops, .link = link, .generation = generation,
		.family = ip->family == CELL_MAP_IPV4 ? PF_INET : PF_INET6, .mtu = ip->mtu };
	errno_t error = ifnet_allocate(&params, &nic->ifp);
	if (!error)
		error = ifnet_set_mtu(nic->ifp, nic->mtu);
	if (!error)
		error = ifnet_set_flags(nic->ifp, IFF_UP | IFF_POINTOPOINT | IFF_MULTICAST, UINT16_MAX);
	if (!error)
		error = ifnet_attach(nic->ifp, NULL);
	if (error) {
		if (nic->ifp)
			(void)ifnet_release(nic->ifp);
		*nic = (struct cell_interface){ 0 };
		return error;
	}
	struct ifnet_attach_proto_param proto = { .input = input, .pre_output = pre_output };
	error = ifnet_attach_protocol(nic->ifp, nic->family, &proto);
	if (!error)
		error = ifnet_set_flags(nic->ifp, IFF_RUNNING, IFF_RUNNING);
	if (error)
		(void)cell_interface_detach(nic);
	return error;
}

errno_t cell_interface_activate(struct cell_interface *nic, struct cell_ip_packet *views, size_t slots,
				uint8_t *storage, size_t bytes)
{
	if (!nic || !nic->ifp || (!nic->ipa.running && !nic->ops.submit) ||
	    __atomic_load_n(&nic->detached, __ATOMIC_ACQUIRE))
		return ENETDOWN;
	struct cell_bsd_provider provider = { nic->ifp, nic, views, slots, storage, bytes, submit, cancel };
	errno_t rc = cell_bsd_bind(&nic->port, nic->link, nic->generation, &provider);
	if (!rc)
		__atomic_store_n(&nic->active, 1, __ATOMIC_RELEASE);
	return rc;
}

static int receive_map(void *context, uint64_t generation, const uint8_t *map, size_t length)
{
	struct cell_interface *nic = context;
	return cell_bsd_input(&nic->port, generation, map, length);
}

errno_t cell_interface_activate_ipa(struct cell_interface *nic, struct cell_ip_packet *views, size_t slots,
				    uint8_t *storage, size_t bytes, const struct cell_ipa_provider *hw)
{
	if (!nic || !nic->ifp || !hw || nic->ops.submit || nic->port.link ||
	    nic->generation != hw->generation || !cell_map_active(nic->link, nic->generation) ||
	    slots < nic->link->map.rx.packets || slots > SIZE_MAX / sizeof *views ||
	    !cell_ipa_separate(hw, nic, sizeof *nic) || !cell_ipa_separate(hw, storage, bytes) ||
	    !cell_ipa_separate(hw, views, slots * sizeof *views))
		return EINVAL;
	if (cell_ipa_bind(&nic->ipa, nic->link, hw, nic, receive_map))
		return ENETDOWN;
	errno_t error = cell_interface_activate(nic, views, slots, storage, bytes);
	if (error)
		cell_ipa_stop(&nic->ipa, nic->generation);
	return error;
}

enum cell_ipa_result cell_interface_event(struct cell_interface *nic, uint64_t generation,
					   const uint8_t event[CELL_GSI_ELEMENT])
{
	if (!nic || nic->generation != generation)
		return CELL_IPA_OBSOLETE;
	enum cell_ipa_result rc = cell_ipa_complete(&nic->ipa, generation, event);
	if (rc == CELL_IPA_ERROR)
		cell_bsd_cancel(&nic->port, generation);
	return rc;
}

errno_t cell_interface_transfer(struct cell_interface *nic, uint64_t generation, mbuf_t packets)
{
	if (!nic || generation != nic->generation || !__atomic_load_n(&nic->active, __ATOMIC_ACQUIRE)) {
		if (packets)
			mbuf_freem_list(packets);
		return ENETDOWN;
	}
	return cell_bsd_output(&nic->port, generation, nic->ifp, packets);
}

errno_t cell_interface_detach(struct cell_interface *nic)
{
	if (!nic || !nic->ifp)
		return EINVAL;
	ifnet_t ifp = nic->ifp;
	__atomic_store_n(&nic->active, 0, __ATOMIC_RELEASE);
	cell_bsd_cancel(&nic->port, nic->generation);
	(void)ifnet_set_flags(ifp, 0, IFF_UP | IFF_RUNNING);
	errno_t rc = ifnet_detach(ifp);
	if (!rc || rc == ENXIO) {
		nic->ifp = NULL;
		(void)ifnet_release(ifp);
	}
	return rc;
}
