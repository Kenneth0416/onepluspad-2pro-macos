/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularController.h"
#include "CellularTelephony.h"
#include <sys/errno.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>

enum { QUEUE_MAX = 128 };

/* DLIL owns no mutable MPSS or DMA state. A bounded FIFO stops producers
 * from consuming unlimited memory during a modem or GSI stall. */
static errno_t queue_packets(void *owner, uint64_t generation, mbuf_t list)
{
	struct cell_controller *c = owner;
	if (!list)
		return EINVAL;
	unsigned count = 1;
	mbuf_t end = list;
	while (mbuf_nextpkt(end)) {
		if (++count > QUEUE_MAX)
			return ENOBUFS;
		end = mbuf_nextpkt(end);
	}
	errno_t error = 0;
	int notify = 0;
	lck_spin_lock(c->lock);
	if (!generation || generation != c->accepting)
		error = ENETDOWN;
	else if (count > QUEUE_MAX - c->queued)
		error = ENOBUFS;
	else {
		if (c->tail)
			mbuf_setnextpkt(c->tail, list);
		else {
			c->head = list;
			notify = 1;
		}
		c->tail = end;
		c->queued += count;
	}
	lck_spin_unlock(c->lock);
	if (notify)
		c->ops.schedule(c->ops.owner);
	return error;
}

static void cancel(void *owner, uint64_t generation)
{
	struct cell_controller *c = owner;
	mbuf_t list = NULL;
	lck_spin_lock(c->lock);
	if (generation == c->accepting) {
		c->accepting = 0;
		list = c->head;
		c->head = c->tail = NULL;
		c->queued = 0;
	}
	lck_spin_unlock(c->lock);
	if (list)
		mbuf_freem_list(list);
}

static void drain(struct cell_controller *c)
{
	struct cell_interface *nic = &c->nic;
	/* Leave queued packets intact until an actual descriptor is free.
	 * Single IP frames fit the smallest negotiated TX aggregate. */
	while (cell_ipa_tx_available(&nic->ipa, c->leased)) {
		lck_spin_lock(c->lock);
		mbuf_t m = c->head;
		if (m) {
			c->head = mbuf_nextpkt(m);
			mbuf_setnextpkt(m, NULL);
			if (!--c->queued)
				c->tail = NULL;
		}
		lck_spin_unlock(c->lock);
		if (!m)
			return;
		uint32_t bytes = (mbuf_flags(m) & MBUF_PKTHDR) ? (uint32_t)mbuf_pkthdr_len(m) : 0;
		errno_t rc = cell_interface_transfer(nic, c->leased, m);
		(void)ifnet_stat_increment_out(nic->ifp, !rc, rc ? 0 : bytes, rc != 0);
		if (rc == ENETDOWN || rc == ENXIO)
			return;
	}
}

static void detached(void *owner, uint64_t generation)
{
	struct cell_controller *c = owner;
	struct cell_controller_ops ops = c->ops;
	(void)generation;
	__atomic_store_n(&c->detached, 1, __ATOMIC_RELEASE);
	ops.schedule(ops.owner);
}

static void retire(struct cell_controller *c)
{
	if (!c->retiring)
		return;
	if (c->nic.ifp) {
		errno_t rc = cell_interface_detach(&c->nic);
		if (c->nic.ifp) {
			c->error = rc;
			return;
		}
	}
	if (c->attached && !__atomic_load_n(&c->detached, __ATOMIC_ACQUIRE))
		return;
	c->ops.release(c->ops.owner, c->leased);
	c->leased = 0;
	c->attached = c->retiring = 0;
	__atomic_store_n(&c->detached, 0, __ATOMIC_RELAXED);
	c->nic = (struct cell_interface){ 0 };
	c->port = (struct cell_controller_port){ 0 };
}

static int approve(void *owner, enum cell_wds_action action, uint64_t generation)
{
	struct cell_controller *c = owner;
	return !c->closing && c->grant.approve(c->grant.owner, action, generation) == 1;
}

static int configure(void *owner, const struct cell_ip_settings *ip)
{
	struct cell_controller *c = owner;
	if (c->pending || c->closing || !ip->generation || (c->leased && !c->retiring))
		return -1;
	/* A new IP lease can arrive before the old interface has detached. */
	c->pending = ip->generation;
	return 0;
}

static void revoke(void *owner, uint64_t generation)
{
	struct cell_controller *c = owner;
	if (generation == c->pending)
		c->pending = 0;
	if (generation != c->leased)
		return;
	cell_host_withdraw(generation);
	cancel(c, generation);
	c->retiring = 1;
	retire(c);
}

static errno_t prepare(struct cell_controller *c, uint64_t gen)
{
	struct cell_uplink *u = &c->runtime.data;
	const struct cell_ip_settings *ip = cell_wds_current(u->link, gen);
	struct cell_controller_port *p = &c->port;
	if (!ip || u->phase != CELL_LINK_CONFIGURING || u->generation != gen ||
	    !cell_map_active(u->link, gen))
		return ESTALE;
	*p = (struct cell_controller_port){ 0 };
	errno_t rc = c->ops.acquire(c->ops.owner, ip, p);
	if (rc)
		return rc;
	c->leased = gen;
	if (p->ipa.generation != gen || !cell_ipa_separate(&p->ipa, c, sizeof *c))
		return EINVAL;
	const struct cell_interface_ops ops = {
		.context = c, .queue_output = queue_packets, .cancel = cancel, .detached = detached
	};
	rc = cell_interface_attach(&c->nic, u->link, gen, p->unit, &ops);
	c->attached = c->nic.link != NULL;
	if (rc)
		return rc;
	lck_spin_lock(c->lock);
	c->accepting = gen;
	lck_spin_unlock(c->lock);
	struct cell_host_binding b = { u, &c->nic, &p->ipa, p->views, p->slots, p->scratch, p->bytes };
	return cell_host_offer(&b);
}

static void dispose(struct cell_controller *c)
{
	if (c->lock)
		lck_spin_free(c->lock, c->group);
	if (c->group)
		lck_grp_free(c->group);
	c->lock = NULL;
	c->group = NULL;
	c->ops = (struct cell_controller_ops){ 0 };
}

errno_t cell_controller_start(struct cell_controller *c, const struct cell_controller_ops *ops)
{
	if (!c || c->group || !ops || !ops->owner || !ops->schedule || !ops->acquire || !ops->release)
		return EINVAL;
	c->ops = *ops;
	c->closing = 0;
	c->group = lck_grp_alloc_init("Sm8750Cellular", NULL);
	if (c->group)
		c->lock = lck_spin_alloc_init(c->group, NULL);
	errno_t rc = c->lock ? cell_host_register(ops->owner, ops->schedule) : ENOMEM;
	if (rc)
		dispose(c);
	return rc;
}

errno_t cell_controller_open(struct cell_controller *c, const struct cell_runtime_config *config,
			     uint8_t *intents, size_t bytes)
{
	if (!c || !c->lock || c->closing || c->runtime.platform.owner || c->leased || !config ||
	    !config->data.provider || !config->data.provider->owner || !config->data.provider->approve)
		return EINVAL;
	struct cell_runtime_config r = *config;
	c->grant = *config->data.provider;
	c->permit = (struct cell_wds_provider){ c, approve };
	r.data.provider = &c->permit;
	r.data.configure = configure;
	r.data.revoke = revoke;
	c->error = 0;
	return cell_runtime_open(&c->runtime, &r, intents, bytes) ? ENXIO : 0;
}

enum cell_mpss_state cell_controller_poll(struct cell_controller *c, uint64_t generation, uint64_t now)
{
	if (!c || !c->lock || generation != c->runtime.edge.generation || now < c->runtime.now)
		return CELL_MPSS_ERROR;
	retire(c);
	if (!c->runtime.platform.owner || c->closing)
		return CELL_MPSS_DOWN;
	cell_telephony_check(c, now);
	enum cell_mpss_state state = cell_runtime_poll(&c->runtime, generation, now);
	if (state == CELL_MPSS_ERROR) {
		cell_telephony_offline(c);
		return state;
	}
	if (c->runtime.paused)
		return state;
	cell_host_run();
	struct cell_uplink *u = &c->runtime.data;
	if (c->pending && !c->leased) {
		uint64_t gen = c->pending;
		c->pending = 0;
		c->error = prepare(c, gen);
		if (c->error)
			(void)cell_uplink_configured(u, gen, 0);
	}
	if (c->leased && !c->retiring) {
		if (c->nic.ipa.running && c->nic.ipa.hw.event_count) {
			enum { EVENT_BUDGET = 64 };
			unsigned consumed;
			if (cell_ipa_poll(&c->nic.ipa, c->leased, EVENT_BUDGET, &consumed) == CELL_IPA_ERROR) {
				c->error = EIO;
				cell_bsd_cancel(&c->nic.port, c->leased);
			} else if (consumed == EVENT_BUDGET) {
				c->ops.schedule(c->ops.owner);
			}
		}
		drain(c);
	}
	/* A socket disconnect, DMA error or address loss can unbind MAP
	 * after the last MPSS pump. Do not leave a dead interface published. */
	if ((u->phase == CELL_LINK_CONFIGURED || u->phase == CELL_LINK_CONFIGURING) && !u->link->map.exclusive)
		(void)cell_uplink_step(u, now);
	cell_telephony_poll(c, now);
	return state;
}

enum cell_ipa_result cell_controller_event(struct cell_controller *c, uint64_t generation,
					    const uint8_t event[CELL_GSI_ELEMENT])
{
	if (!c || !generation || generation != c->leased || c->retiring)
		return CELL_IPA_OBSOLETE;
	enum cell_ipa_result rc = cell_interface_event(&c->nic, generation, event);
	if (rc == CELL_IPA_ERROR)
		c->ops.schedule(c->ops.owner);
	else if (rc == CELL_IPA_OK)
		drain(c);
	return rc;
}

void cell_controller_sleep(struct cell_controller *c, uint64_t generation)
{
	if (!c || !c->lock || c->runtime.edge.generation != generation || !c->runtime.platform.owner)
		return;
	cell_telephony_sleep(c, 1);
	cell_runtime_sleep(&c->runtime, generation);
}

errno_t cell_controller_wake(struct cell_controller *c, uint64_t generation, uint64_t now)
{
	if (!c || !c->lock || !c->runtime.paused || c->runtime.edge.generation != generation ||
	    now < c->runtime.now)
		return EINVAL;
	cell_telephony_check(c, now);
	if (cell_runtime_wake(&c->runtime, generation, now))
		return ENETDOWN;
	cell_telephony_sleep(c, 0);
	c->ops.schedule(c->ops.owner);
	return 0;
}

void cell_controller_close(struct cell_controller *c, uint64_t generation)
{
	if (!c || !c->lock || generation != c->runtime.edge.generation)
		return;
	cell_telephony_offline(c);
	cell_runtime_close(&c->runtime, generation);
	retire(c);
}

errno_t cell_controller_stop(struct cell_controller *c)
{
	if (!c || !c->lock)
		return EINVAL;
	if (c->runtime.platform.owner)
		return EBUSY;
	c->closing = 1;
	retire(c);
	if (c->leased)
		return EBUSY;
	errno_t rc = cell_telephony_unregister(c);
	if (rc && rc != ENOENT)
		return rc;
	rc = cell_host_unregister();
	if (!rc)
		dispose(c);
	return rc;
}
