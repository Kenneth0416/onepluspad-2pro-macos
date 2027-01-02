/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularUplink.h"

static enum cell_uplink_phase enter(struct cell_uplink *u, enum cell_uplink_phase phase)
{
	u->since = u->clock;
	u->phase = phase;
	return phase;
}

static void withdraw(struct cell_uplink *u)
{
	if (!u->published)
		return;
	u->published = 0;
	cell_map_unbind(u->link, u->generation);
	u->config.revoke(u->config.provider->owner, u->generation);
}

static void cancel_pending(struct cell_uplink *u)
{
	struct cell_link *l = u->link;
	if (l->mux.provider == u->config.provider && l->mux.generation == u->generation &&
	    !l->session.provider)
		cell_mux_lost(l);
	if (l->session.provider == u->config.provider && l->session.generation == u->generation) {
		cell_wds_timeout(l, l->session.transaction);
		cell_expire(l, CELL_WDS_SETTINGS, l->waiting[CELL_WDS_SETTINGS]);
	}
	if (l->wda && l->wda->generation == u->generation)
		cell_wda_timeout(l->wda, l->wda->transaction);
}

static enum cell_uplink_phase fail(struct cell_uplink *u)
{
	withdraw(u);
	cancel_pending(u);
	u->wanted = 0;
	return enter(u, CELL_LINK_FAILED);
}

int cell_uplink_open(struct cell_uplink *u, struct cell_link *l, const struct cell_uplink_config *c)
{
	if (!u || u->link || !l || !c || !c->timeout || !c->provider || !c->provider->owner ||
	    !c->provider->approve || !c->configure || !c->revoke || !c->rx.bytes || !c->rx.packets ||
	    !c->tx.bytes || !c->tx.packets || l->map.exclusive || l->session.provider || l->mux.provider ||
	    (c->format && !cell_map_header_size(c->format)) ||
	    (c->format == CELL_MAP_CSUM_V5 && c->tx.padding != CELL_MAP_NO_PAD))
		return -1;
	*u = (struct cell_uplink){ .link = l, .config = *c };
	if (!u->config.format)
		u->config.format = CELL_MAP_PLAIN_V1;
	return 0;
}

static uint64_t next_generation(struct cell_uplink *u)
{
	uint64_t last = u->generation;
	if (last < u->link->map.generation)
		last = u->link->map.generation;
	if (last < u->link->mux.generation)
		last = u->link->mux.generation;
	return last + 1;
}

int cell_uplink_connect(struct cell_uplink *u, uint64_t now)
{
	if (!u || !u->link || now < u->clock ||
	    (u->phase != CELL_LINK_IDLE && u->phase != CELL_LINK_FAILED) ||
	    u->link->session.provider || u->link->map.exclusive || u->link->mux.provider)
		return -1;
	u->clock = now;
	u->wanted = 1;
	u->was_up = 0;
	/* An explicit connection request may refresh a previous failed
	 * read once. Never retry the same denial inside the discovery loop,
	 * or reissue a transmitted Start with an uncertain result. */
	for (unsigned i = CELL_UIM; i <= CELL_WDS; i++) {
		enum cell_result state = u->link->status.source[i];
		if (!u->link->waiting[i] && (state == CELL_EXPIRED || state == CELL_QUEUE_FULL ||
					      state == CELL_REFUSED))
			u->link->status.source[i] = CELL_STALE;
	}
	enter(u, CELL_LINK_DISCOVERY);
	return 0;
}

static enum cell_uplink_phase discover(struct cell_uplink *u)
{
	struct cell_link *l = u->link;
	if (!l->router.hello_received || !l->wda || !l->wda->server)
		return u->phase;
	/* UIM invalidates earlier NAS and WDS snapshots even on an insertion. */
	for (unsigned i = CELL_UIM; i <= CELL_WDS; i++) {
		if (!l->remote[i] || l->waiting[i])
			return u->phase;
		if (l->status.source[i] == CELL_STALE)
			return cell_refresh(l, i) ? fail(u) : u->phase;
		if (l->status.source[i] != CELL_VALID)
			return fail(u);
	}
	if (l->status.bearer == PDN_UP)
		return fail(u); /* never adopt a foreign bearer */
	if (cell_bearer_state(&l->status) != CELL_NO_BEARER || l->status.bearer != PDN_DOWN)
		return u->phase;
	u->generation = next_generation(u);
	if (!u->generation || cell_mux_bind(l, u->config.provider, u->generation, u->config.target))
		return fail(u);
	return enter(u, CELL_LINK_BIND);
}

static enum cell_uplink_phase configure(struct cell_uplink *u)
{
	struct cell_link *l = u->link;
	const struct cell_mux_target *t = &u->config.target;
	const struct cell_map_route r = {
		.generation = u->generation, .local_node = l->router.local_node,
		.client_port = l->first_port + CELL_WDS, .peer_node = l->router.remote_node,
		.server_port = l->remote[CELL_WDS], .wds_instance = l->instances[CELL_WDS],
		.mux_id = t->mux_id, .exclusive = 1, .format = u->config.format,
		.rx = u->config.rx, .tx = u->config.tx
	};
	struct cell_wda_endpoint ep = { t->endpoint_type, t->interface_number };
	if (cell_wda_bind_map(l->wda, ep, &r))
		return fail(u);
	u->published = 1;
	if (u->config.configure(u->config.provider->owner, &l->settings))
		return fail(u);
	return enter(u, CELL_LINK_CONFIGURING);
}

static int owns(const struct cell_uplink *u)
{
	const struct cell_wds_session *s = &u->link->session;
	return s->provider == u->config.provider && s->owner == u->config.provider->owner &&
	       s->generation == u->generation && s->phase == CELL_WDS_OWNED;
}

static enum cell_uplink_phase reconfigure(struct cell_uplink *u)
{
	struct cell_link *l = u->link;
	withdraw(u);
	if (l->status.reconfigure && !l->waiting[CELL_WDS] && cell_refresh(l, CELL_WDS))
		return fail(u);
	if (cell_bearer_state(&l->status) == CELL_BEARER_READY) {
		uint64_t generation = next_generation(u);
		if (!generation || cell_wds_request(l, generation))
			return fail(u);
		u->generation = generation;
	}
	return u->phase == CELL_LINK_SETTINGS ? u->phase : enter(u, CELL_LINK_SETTINGS);
}

enum cell_uplink_phase cell_uplink_step(struct cell_uplink *u, uint64_t now)
{
	if (!u || !u->link)
		return CELL_LINK_FAILED;
	if (now < u->clock)
		return fail(u);
	u->clock = now;
	struct cell_link *l = u->link;
	const struct cell_wds_provider *p = u->config.provider;
	if (u->phase == CELL_LINK_IDLE || u->phase == CELL_LINK_FAILED || u->phase == CELL_LINK_PAUSED)
		return u->phase;
	if (u->phase == CELL_LINK_RETRY) {
		if (now - u->since < u->config.reconnect)
			return u->phase;
		enter(u, CELL_LINK_DISCOVERY);
	}
	if (u->phase == CELL_LINK_STOP) {
		if (l->session.phase == CELL_WDS_ENDED)
			return enter(u, CELL_LINK_IDLE);
		if (l->session.phase != CELL_WDS_STOPPING)
			return fail(u);
	}
	if (u->phase >= CELL_LINK_SETTINGS && u->phase <= CELL_LINK_CONFIGURED && !owns(u)) {
		withdraw(u);
		if (u->wanted && u->was_up && u->config.reconnect && !l->session.provider &&
		    (l->session.phase == CELL_WDS_ENDED || l->status.source[CELL_WDS] == CELL_STALE ||
		     !l->router.hello_received))
			return enter(u, CELL_LINK_RETRY);
		return fail(u);
	}
	if (u->phase != CELL_LINK_CONFIGURED && now - u->since >= u->config.timeout)
		return fail(u);
	switch (u->phase) {
	case CELL_LINK_DISCOVERY:
		return discover(u);
	case CELL_LINK_BIND:
		if (l->mux.phase == CELL_MUX_BINDING)
			break;
		if (l->mux.phase != CELL_MUX_BOUND || cell_mux_set_family(l, p, u->generation))
			return fail(u);
		return enter(u, CELL_LINK_FAMILY);
	case CELL_LINK_FAMILY:
		if (l->mux.phase == CELL_MUX_SELECTING)
			break;
		if (l->mux.phase != CELL_MUX_READY || cell_wds_start(l, p, u->generation))
			return fail(u);
		return enter(u, CELL_LINK_START);
	case CELL_LINK_START:
		if (l->session.phase == CELL_WDS_STARTING)
			break;
		if (!owns(u))
			return fail(u);
		if (!u->wanted)
			return cell_uplink_disconnect(u, now) ? fail(u) : u->phase;
		enter(u, CELL_LINK_SETTINGS);
		/* A packet indication can precede the Start response. */
		/* fall through */
	case CELL_LINK_SETTINGS: {
		if (l->waiting[CELL_WDS] || l->waiting[CELL_WDS_SETTINGS] || l->status.bearer == PDN_SUSPENDED ||
		    l->status.bearer == PDN_STARTING)
			break;
		if (l->session.reconfigured)
			return reconfigure(u);
		const struct cell_mux_target *t = &u->config.target;
		struct cell_wda_endpoint ep = { t->endpoint_type, t->interface_number };
		const struct cell_ip_settings *ip = cell_wds_current(l, u->generation);
		if (!ip || ip->family != t->family || cell_wda_query(l->wda, u->generation, ep))
			return fail(u);
		return enter(u, CELL_LINK_FORMAT);
	}
	case CELL_LINK_FORMAT:
		if (l->session.reconfigured)
			return reconfigure(u);
		if (!l->wda)
			return fail(u);
		if (l->wda->state == CELL_WDA_PENDING)
			break;
		return cell_wda_matches_format(l->wda, u->config.format) ? configure(u) : fail(u);
	case CELL_LINK_CONFIGURING:
	case CELL_LINK_CONFIGURED:
		if (l->session.reconfigured)
			return reconfigure(u);
		if (!l->map.exclusive || l->map.generation != u->generation)
			return fail(u);
		break;
	default: break;
	}
	return u->phase;
}

int cell_uplink_configured(struct cell_uplink *u, uint64_t generation, int success)
{
	if (!u || !u->link || u->phase != CELL_LINK_CONFIGURING || u->generation != generation)
		return -1;
	if (success != 1 || !owns(u) || !cell_map_active(u->link, generation)) {
		fail(u);
		return -1;
	}
	u->was_up = 1;
	enter(u, CELL_LINK_CONFIGURED);
	return 0;
}

int cell_uplink_disconnect(struct cell_uplink *u, uint64_t now)
{
	if (!u || !u->link || now < u->clock || u->phase == CELL_LINK_PAUSED)
		return -1;
	u->clock = now;
	u->wanted = 0;
	if (u->phase == CELL_LINK_STOP ||
	    (u->phase == CELL_LINK_START && u->link->session.phase == CELL_WDS_STARTING &&
	     u->link->session.submitted))
		return 0;
	if (u->phase == CELL_LINK_START && u->link->session.phase == CELL_WDS_STARTING)
		cancel_pending(u);
	if (owns(u)) {
		if (cell_wds_stop(u->link, u->config.provider, u->generation))
			return -1;
		withdraw(u);
		enter(u, CELL_LINK_STOP);
		return 0;
	}
	if (u->link->session.provider)
		return -1;
	cancel_pending(u);
	withdraw(u);
	enter(u, CELL_LINK_IDLE);
	return 0;
}

void cell_uplink_suspend(struct cell_uplink *u)
{
	if (!u || !u->link || u->phase == CELL_LINK_PAUSED)
		return;
	withdraw(u);
	cancel_pending(u);
	cell_wds_suspend(u->link);
	enter(u, CELL_LINK_PAUSED);
}

int cell_uplink_wake(struct cell_uplink *u, uint64_t now)
{
	if (!u || !u->link || u->phase != CELL_LINK_PAUSED || now < u->clock)
		return -1;
	u->clock = now;
	if (u->wanted && u->config.reconnect)
		enter(u, CELL_LINK_DISCOVERY);
	else
		enter(u, CELL_LINK_IDLE);
	return 0;
}

void cell_uplink_close(struct cell_uplink *u)
{
	if (u && u->link) {
		cell_uplink_suspend(u);
		*u = (struct cell_uplink){ 0 };
	}
}
