/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularMux.h"
#include "CellularWda.h"

/* libqmi 1cad4859 qmi-service-wds.json:2111-2122,2310-2337 and
 * qmi-enums-wds.h:60-64. ModemManager 2c0ecd73 mm-bearer-qmi.c:
 * 2090-2124,2235-2269 binds endpoint + MUX before setting one family.
 * Omit the optional tethered-client TLV. No guessed IPA defaults. */
static int idle(const struct cell_link *link)
{
	return link && link->router.hello_received && link->remote[CELL_WDS] &&
	       !link->session.provider && !link->session.transaction && !link->map.exclusive &&
	       !link->waiting[CELL_WDS] && !link->waiting[CELL_WDS_SETTINGS] &&
	       cell_bearer_state(&link->status) == CELL_NO_BEARER &&
	       link->status.bearer == PDN_DOWN && !link->status.reconfigure;
}

static int same(const struct cell_link *link, const struct cell_wds_provider *p)
{
	const struct cell_mux *m = &link->mux;

	return p && p == m->provider && p->owner == m->owner && link->router.hello_received &&
	       m->node == link->router.remote_node && m->server == link->remote[CELL_WDS] &&
	       m->instance == link->instances[CELL_WDS];
}

static void revoke(struct cell_mux *m, enum cell_mux_phase phase)
{
	/* Pin the client to its original target even on an uncertain outcome. */
	m->phase = phase;
	m->provider = NULL;
	m->owner = NULL;
	m->transaction = m->submitted = 0;
}

void cell_mux_lost(struct cell_link *link)
{
	if (link && link->mux.provider)
		revoke(&link->mux, CELL_MUX_LOST);
}

void cell_mux_status(struct cell_link *link)
{
	if (link && link->mux.provider && !link->session.provider && !idle(link))
		cell_mux_lost(link);
}

void cell_mux_timeout(struct cell_link *link, uint16_t transaction)
{
	if (link && transaction && link->mux.transaction == transaction)
		revoke(&link->mux, CELL_MUX_EXPIRED);
}

static int queue(struct cell_link *link, enum cell_wds_action action)
{
	struct cell_mux *m = &link->mux;
	const struct cell_mux_target *t = &m->target;
	uint32_t i = t->interface_number;
	int bind = action == CELL_WDS_BIND_MUX;
	uint16_t tid = ++link->session.sequence;
	uint8_t msg[QCOM_QMI_HEADER + 15] = {
		QCOM_QMI_REQUEST, tid, tid >> 8, action, 0, 15, 0,
		0x10, 8, 0, t->endpoint_type, 0, 0, 0, i, i >> 8, i >> 16, i >> 24,
		0x11, 1, 0, t->mux_id
	};

	if (!bind) {
		msg[5] = 4;
		msg[7] = msg[8] = 1;
		msg[10] = t->family == CELL_MAP_IPV4 ? 4 : 6;
	}
	m->transaction = tid;
	m->phase = bind ? CELL_MUX_BINDING : CELL_MUX_SELECTING;
	m->submitted = 0;
	if (!qcom_qrtr_send_data(&link->router, link->first_port + CELL_WDS, m->node, m->server,
				 msg, QCOM_QMI_HEADER + msg[5]))
		return 0;
	m->transaction = 0;
	if (bind)
		revoke(m, CELL_MUX_REFUSED);
	else
		m->phase = CELL_MUX_BOUND; /* no handoff, explicit retry allowed */
	return -1;
}

int cell_mux_bind(struct cell_link *link, const struct cell_wds_provider *p,
		  uint64_t generation, struct cell_mux_target t)
{
	/* qmi-enums.h:195-202 and qmi-device.h:862-887. */
	if (!idle(link) || !p || !p->owner || !p->approve || generation <= link->map.generation ||
	    link->session.sequence > UINT16_MAX - 4 || !t.endpoint_type || t.endpoint_type > 6 ||
	    t.interface_number == UINT32_MAX || !t.mux_id || t.mux_id > 254 ||
	    (t.family != CELL_MAP_IPV4 && t.family != CELL_MAP_IPV6))
		return -1;
	struct cell_mux *m = &link->mux;

	if (m->provider || generation <= m->generation ||
	    (m->phase != CELL_MUX_OFF && (t.endpoint_type != m->target.endpoint_type ||
	     t.interface_number != m->target.interface_number || t.mux_id != m->target.mux_id ||
	     t.family != m->target.family)))
		return -1;
	if (p->approve(p->owner, CELL_WDS_BIND_MUX, generation) != 1)
		return -1;
	*m = (struct cell_mux){ .target = t, .generation = generation, .provider = p, .owner = p->owner,
		.node = link->router.remote_node, .server = link->remote[CELL_WDS],
		.instance = link->instances[CELL_WDS] };
	return queue(link, CELL_WDS_BIND_MUX);
}

int cell_mux_set_family(struct cell_link *link, const struct cell_wds_provider *p, uint64_t generation)
{
	if (!idle(link) || link->mux.phase != CELL_MUX_BOUND || !same(link, p) ||
	    generation != link->mux.generation || link->session.sequence > UINT16_MAX - 3 ||
	    !p->approve || p->approve(p->owner, CELL_WDS_SET_FAMILY, generation) != 1)
		return -1;
	return queue(link, CELL_WDS_SET_FAMILY);
}

static int matches(const struct cell_link *link, uint16_t tid, uint16_t id)
{
	if (!idle(link) || !tid || tid != link->mux.transaction || !same(link, link->mux.provider))
		return 0;
	return (id == CELL_WDS_BIND_MUX && link->mux.phase == CELL_MUX_BINDING) ||
	       (id == CELL_WDS_SET_FAMILY && link->mux.phase == CELL_MUX_SELECTING);
}

int cell_mux_queued(const struct cell_link *link, uint16_t tid, uint16_t id)
{
	return matches(link, tid, id) && !link->mux.submitted;
}

int cell_mux_submitted(struct cell_link *link, uint16_t tid, uint16_t id)
{
	if (!cell_mux_queued(link, tid, id))
		return -1;
	link->mux.submitted = 1;
	return 0;
}

void cell_mux_reply(struct cell_link *link, const QcomQmiMessage *reply, int complete)
{
	if (!reply || reply->type != QCOM_QMI_RESPONSE || !matches(link, reply->transaction, reply->message) ||
	    !link->mux.submitted)
		return;
	struct cell_mux *m = &link->mux;
	const uint8_t *v = reply->tlvs;

	/* Both responses contain exactly one standard operation result. */
	if (!complete || reply->length != 7 || !v || v[0] != 2 || v[1] != 4 || v[2]) {
		revoke(m, CELL_MUX_LOST);
		return;
	}
	if (v[3] || v[4] || v[5] || v[6]) {
		revoke(m, CELL_MUX_REFUSED);
		return;
	}
	m->phase = reply->message == CELL_WDS_BIND_MUX ? CELL_MUX_BOUND : CELL_MUX_READY;
	m->transaction = m->submitted = 0;
}

int cell_mux_start_allowed(const struct cell_link *link, const struct cell_wds_provider *p, uint64_t generation)
{
	return link && (link->mux.phase == CELL_MUX_OFF ||
	       (link->mux.phase == CELL_MUX_READY && generation == link->mux.generation && idle(link) && same(link, p)));
}

int cell_mux_map_allowed(const struct cell_link *link, const struct cell_map_route *route)
{
	if (!link || !route)
		return 0;
	const struct cell_mux *m = &link->mux;
	const struct cell_wda *w = link->wda;
	if (m->phase == CELL_MUX_OFF) {
		if (!w || w->generation != route->generation)
			return route->format == CELL_MAP_PLAIN_V1;
		return cell_wda_matches_format(w, route->format);
	}
	const struct cell_ip_settings *ip = cell_wds_current(link, route->generation);

	return m->phase == CELL_MUX_READY && link->session.phase == CELL_WDS_OWNED &&
	       same(link, link->session.provider) && link->session.generation == route->generation &&
	       route->generation >= m->generation && ip && ip->family == m->target.family &&
	       route->mux_id == m->target.mux_id && cell_wda_matches_format(w, route->format) && w->link == link &&
	       w->generation == route->generation && w->node == m->node && w->server &&
	       w->endpoint.type == m->target.endpoint_type && w->endpoint.interface_number == m->target.interface_number &&
	       route->rx.bytes == w->rx_bytes && route->rx.packets == w->rx_packets &&
	       route->tx.bytes <= w->tx_bytes && route->tx.packets <= w->tx_packets;
}
