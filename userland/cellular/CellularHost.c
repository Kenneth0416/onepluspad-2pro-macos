/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularHost.h"
#include <sys/errno.h>
#include <sys/kern_control.h>
#include <kern/locks.h>
#include <net/kpi_interface.h>

_Static_assert(sizeof(struct cell_host_snapshot) == 96, "network snapshot ABI");
_Static_assert(sizeof(struct cell_host_reply) == 24, "network reply ABI");

/* XNU bsd/sys/kern_control.h:165-170,230-306,323-377. Socket callbacks
 * only exchange value copies. Never take a network or workloop lock while
 * holding this mutex. There is no public socket operation to start data. */
static struct {
	lck_grp_t *group;
	lck_mtx_t *lock;
	kern_ctl_ref ref;
	void *owner;
	void (*schedule)(void *);
	struct cell_host_binding binding;
	struct cell_host_snapshot current;
	struct cell_host_reply reply;
	uint32_t unit;
	int pending, processing, closing;
} host;

static errno_t connected(kern_ctl_ref ref, struct sockaddr_ctl *address, void **info)
{
	errno_t rc = EBUSY;
	lck_mtx_lock(host.lock);
	if (ref == host.ref && !host.closing && !host.unit && !host.pending && !host.processing && address->sc_unit) {
		host.unit = address->sc_unit;
		*info = &host;
		rc = 0;
	}
	lck_mtx_unlock(host.lock);
	return rc;
}

static errno_t disconnected(kern_ctl_ref ref, uint32_t unit, void *info)
{
	int notify = 0;
	lck_mtx_lock(host.lock);
	if (ref == host.ref && info == &host && unit == host.unit) {
		host.unit = 0;
		if (host.current.generation) {
			host.reply = (struct cell_host_reply){ .generation = host.current.generation, .error = ENOTCONN };
			host.pending = 1;
		}
		notify = 1;
	}
	lck_mtx_unlock(host.lock);
	if (notify)
		host.schedule(host.owner);
	return 0;
}

static errno_t snapshot(kern_ctl_ref ref, uint32_t unit, void *info, int opt, void *out, size_t *length)
{
	if (opt != CELL_HOST_GET || !length || !out || *length < sizeof host.current)
		return EINVAL;
	errno_t rc = ENOTCONN;
	lck_mtx_lock(host.lock);
	if (ref == host.ref && info == &host && unit && unit == host.unit) {
		__builtin_memcpy(out, &host.current, sizeof host.current);
		*length = sizeof host.current;
		rc = 0;
	}
	lck_mtx_unlock(host.lock);
	return rc;
}

static errno_t acknowledge(kern_ctl_ref ref, uint32_t unit, void *info, int opt, void *in, size_t length)
{
	if (opt != CELL_HOST_REPLY || !in || length != sizeof host.reply)
		return EINVAL;
	struct cell_host_reply reply;
	__builtin_memcpy(&reply, in, sizeof reply);
	if (reply.version != CELL_HOST_ABI || !reply.generation ||
	    (reply.stage != CELL_HOST_ADDRESS && reply.stage != CELL_HOST_PUBLISH))
		return EINVAL;
	errno_t rc = ESTALE;
	lck_mtx_lock(host.lock);
	if (ref == host.ref && info == &host && unit && unit == host.unit && !host.closing &&
	    !host.pending && !host.processing && reply.generation == host.current.generation &&
	    reply.index == host.current.index && reply.stage == host.current.stage) {
		host.reply = reply;
		host.pending = 1;
		rc = 0;
	}
	lck_mtx_unlock(host.lock);
	if (!rc)
		host.schedule(host.owner);
	return rc;
}

static void notify(uint32_t unit)
{
	/* A full receive queue already contains a wakeup. The client always
	 * reads the newest snapshot, including immediately after connect. */
	uint8_t token = 1;
	if (unit)
		(void)ctl_enqueuedata(host.ref, unit, &token, sizeof token, CTL_DATA_EOR);
}

static void dispose(void)
{
	if (host.lock)
		lck_mtx_free(host.lock, host.group);
	if (host.group)
		lck_grp_free(host.group);
	__builtin_memset(&host, 0, sizeof host);
}

errno_t cell_host_register(void *owner, void (*schedule)(void *))
{
	if (!owner || !schedule || host.lock)
		return EINVAL;
	struct kern_ctl_reg reg = {
		.ctl_name = CELL_HOST_NAME, .ctl_flags = CTL_FLAG_PRIVILEGED,
		.ctl_connect = connected, .ctl_disconnect = disconnected,
		.ctl_getopt = snapshot, .ctl_setopt = acknowledge
	};
	host.owner = owner;
	host.schedule = schedule;
	host.current.version = CELL_HOST_ABI;
	host.group = lck_grp_alloc_init(CELL_HOST_NAME, NULL);
	if (host.group)
		host.lock = lck_mtx_alloc_init(host.group, NULL);
	errno_t rc = host.lock ? ctl_register(&reg, &host.ref) : ENOMEM;
	if (rc)
		dispose();
	return rc;
}

errno_t cell_host_offer(const struct cell_host_binding *b)
{
	if (!host.lock || !b || !b->nic || !b->nic->ifp || !b->uplink || !b->ipa ||
	    !b->storage || !b->views || !b->slots || !b->bytes)
		return EINVAL;
	const struct cell_interface *nic = b->nic;
	const struct cell_ip_settings *ip = cell_wds_current(nic->link, nic->generation);
	if (!ip || b->uplink->link != nic->link || b->uplink->generation != nic->generation ||
	    b->ipa->generation != nic->generation || !cell_map_active(nic->link, nic->generation))
		return ENETDOWN;
	struct cell_host_snapshot v = {
		.version = CELL_HOST_ABI, .stage = CELL_HOST_ADDRESS, .index = ifnet_index(nic->ifp),
		.generation = ip->generation, .mtu = ip->mtu, .family = ip->family, .prefix = ip->prefix,
		.gateway_prefix = ip->gateway_prefix, .has_gateway = ip->has_gateway, .dns_mask = ip->dns_mask
	};
	if (!v.index)
		return ENXIO;
	__builtin_memcpy(v.address, ip->address, sizeof v.address);
	__builtin_memcpy(v.gateway, ip->gateway, sizeof v.gateway);
	__builtin_memcpy(v.dns, ip->dns, sizeof v.dns);
	lck_mtx_lock(host.lock);
	if (host.closing || host.current.generation) {
		lck_mtx_unlock(host.lock);
		return EBUSY;
	}
	host.binding = *b;
	host.current = v;
	uint32_t unit = host.unit;
	lck_mtx_unlock(host.lock);
	notify(unit);
	return 0;
}

void cell_host_run(void)
{
	if (!host.lock)
		return;
	lck_mtx_lock(host.lock);
	struct cell_host_reply reply = host.reply;
	struct cell_host_binding b = host.binding;
	int pending = host.pending;
	if (pending)
		host.processing = 1;
	host.pending = 0;
	host.reply = (struct cell_host_reply){ 0 };
	lck_mtx_unlock(host.lock);
	if (!pending)
		return;
	if (!b.nic || !b.uplink || reply.generation != b.nic->generation ||
	    reply.generation != b.uplink->generation) {
		cell_host_withdraw(reply.generation);
		return;
	}
	uint64_t gen = reply.generation;
	int failed = reply.error != 0;
	if (!failed && reply.stage == CELL_HOST_ADDRESS)
		failed = cell_interface_activate_ipa(b.nic, b.views, b.slots, b.storage, b.bytes, b.ipa) != 0;
	if (!failed && reply.stage == CELL_HOST_PUBLISH)
		failed = cell_bsd_recheck(&b.nic->port, gen) || cell_uplink_configured(b.uplink, gen, 1);
	if (failed) {
		cell_bsd_cancel(&b.nic->port, gen);
		if (b.uplink->phase == CELL_LINK_CONFIGURING)
			(void)cell_uplink_configured(b.uplink, gen, 0);
		cell_host_withdraw(gen);
		return;
	}
	lck_mtx_lock(host.lock);
	uint32_t unit = host.unit;
	host.processing = 0;
	if (host.current.generation == gen)
		host.current.stage = reply.stage == CELL_HOST_ADDRESS ? CELL_HOST_PUBLISH : CELL_HOST_LIVE;
	lck_mtx_unlock(host.lock);
	notify(unit);
}

void cell_host_withdraw(uint64_t generation)
{
	if (!host.lock || !generation)
		return;
	lck_mtx_lock(host.lock);
	uint32_t unit = 0;
	if (generation == host.current.generation) {
		host.current = (struct cell_host_snapshot){ .version = CELL_HOST_ABI };
		host.binding = (struct cell_host_binding){ 0 };
		host.pending = host.processing = 0;
		host.reply = (struct cell_host_reply){ 0 };
		unit = host.unit;
	}
	lck_mtx_unlock(host.lock);
	notify(unit);
}

errno_t cell_host_unregister(void)
{
	if (!host.lock)
		return EINVAL;
	lck_mtx_lock(host.lock);
	if (host.current.generation) {
		lck_mtx_unlock(host.lock);
		return EBUSY;
	}
	host.closing = 1;
	host.current.stage = CELL_HOST_EXIT;
	uint32_t unit = host.unit;
	lck_mtx_unlock(host.lock);
	if (unit) {
		notify(unit);
		return EBUSY;
	}
	errno_t rc = ctl_deregister(host.ref);
	if (!rc)
		dispose();
	return rc;
}
