/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularWDSInternal.h"

/* libqmi 1cad4859 data/qmi-service-wds.json:797-949. No preference
 * TLVs, autoconnect option or global handle. The latter is 0xffffffff
 * (ModemManager 2c0ecd73 src/mm-bearer-qmi.c:44,1277-1282). */
static int same_client(const struct cell_link *link)
{
	const struct cell_wds_session *s = &link->session;

	return link->router.hello_received && s->node == link->router.remote_node &&
	       s->server && s->server == link->remote[CELL_WDS] && s->generation == link->map.generation;
}

static int down(const struct cell_link *link)
{
	return cell_bearer_state(&link->status) == CELL_NO_BEARER &&
	       link->status.bearer == PDN_DOWN && !link->status.reconfigure;
}

static void finish(struct cell_link *link, enum cell_wds_phase phase)
{
	struct cell_wds_session *s = &link->session;

	cell_mux_lost(link);
	*s = (struct cell_wds_session){ .phase = phase, .sequence = s->sequence, .generation = s->generation };
	cell_map_unbind(link, link->map.generation);
}

void wds_lost(struct cell_link *link)
{
	cell_mux_lost(link);
	if (link->session.provider)
		finish(link, CELL_WDS_UNCERTAIN);
}

void cell_wds_suspend(struct cell_link *link)
{
	if (!link)
		return;
	wds_lost(link);
	cell_map_unbind(link, link->map.generation);
	for (unsigned i = CELL_UIM; i <= CELL_WDS; i++) {
		link->waiting[i] = 0;
		link->status.source[i] = CELL_STALE;
	}
	link->status.sim = SIM_UNKNOWN;
	link->status.serving = (struct cell_serving){ .registration = REG_UNKNOWN };
	link->status.bearer = PDN_UNKNOWN;
	link->status.reconfigure = 0;
}

void cell_wds_timeout(struct cell_link *link, uint16_t transaction)
{
	if (link && transaction && link->session.transaction == transaction) {
		wds_lost(link);
		link->status.source[CELL_WDS] = CELL_STALE;
		link->status.bearer = PDN_UNKNOWN;
	}
}

int cell_wds_queued(const struct cell_link *link, uint16_t transaction, uint16_t message)
{
	if (message == CELL_WDS_BIND_MUX || message == CELL_WDS_SET_FAMILY)
		return cell_mux_queued(link, transaction, message);
	if (!link || !transaction || !same_client(link))
		return 0;
	const struct cell_wds_session *s = &link->session;

	if (!s->provider || s->owner != s->provider->owner || s->submitted || transaction != s->transaction)
		return 0;
	if (message == CELL_WDS_START_DEFAULT)
		return s->phase == CELL_WDS_STARTING && down(link);
	return message == CELL_WDS_STOP_OWNED && s->phase == CELL_WDS_STOPPING &&
	       s->handle && s->handle != UINT32_MAX && cell_bearer_state(&link->status) == CELL_BEARER_READY;
}

int cell_wds_submitted(struct cell_link *link, uint16_t transaction, uint16_t message)
{
	if (message == CELL_WDS_BIND_MUX || message == CELL_WDS_SET_FAMILY)
		return cell_mux_submitted(link, transaction, message);
	if (!cell_wds_queued(link, transaction, message))
		return -1;
	link->session.submitted = 1;
	return 0;
}

static int action(struct cell_link *link, const struct cell_wds_provider *p, uint64_t generation,
		  enum cell_wds_action command)
{
	if (!link || !p || !p->owner || !p->approve || !link->router.hello_received ||
	    !link->remote[CELL_WDS] || link->waiting[CELL_WDS] || link->session.transaction)
		return -1;
	struct cell_wds_session *s = &link->session;
	int start = command == CELL_WDS_START_DEFAULT;

	/* Do not recycle an action transaction across delayed replies/reopens. */
	if (s->sequence == UINT16_MAX || (start && s->sequence == UINT16_MAX - 1))
		return -1;
	if (start) {
		if (s->provider || generation <= link->map.generation || link->map.exclusive ||
		    link->waiting[CELL_WDS_SETTINGS] || !down(link))
			return -1;
	} else if (s->phase != CELL_WDS_OWNED || s->provider != p || s->owner != p->owner || generation != s->generation ||
		   s->reconfigured || !s->handle || s->handle == UINT32_MAX || !same_client(link) ||
		   cell_bearer_state(&link->status) != CELL_BEARER_READY) {
		return -1;
	}
	if (p->approve(p->owner, command, generation) != 1)
		return -1;
	cell_map_unbind(link, link->map.generation);
	if (start) {
		link->map = (struct cell_map_route){ .generation = generation };
		link->status.source[CELL_WDS_SETTINGS] = CELL_STALE;
		s->generation = generation;
		s->provider = p;
		s->owner = p->owner;
		s->node = link->router.remote_node;
		s->server = link->remote[CELL_WDS];
	}
	s->phase = start ? CELL_WDS_STARTING : CELL_WDS_STOPPING;
	s->submitted = 0;
	s->transaction = ++s->sequence;
	uint32_t h = s->handle;
	uint8_t qmi[] = { QCOM_QMI_REQUEST, s->transaction, s->transaction >> 8, command, 0,
			  start ? 0 : 7, 0, 1, 4, 0, h, h >> 8, h >> 16, h >> 24 };

	if (!qcom_qrtr_send_data(&link->router, link->first_port + CELL_WDS, s->node, s->server,
				 qmi, start ? QCOM_QMI_HEADER : sizeof qmi))
		return 0;
	/* No handoff. Only a previously confirmed owner may retry a rejected queue. */
	s->transaction = 0;
	if (start)
		finish(link, CELL_WDS_REJECTED);
	else
		s->phase = CELL_WDS_OWNED;
	return -1;
}

int cell_wds_start(struct cell_link *link, const struct cell_wds_provider *provider, uint64_t generation)
{
	if (!cell_mux_start_allowed(link, provider, generation))
		return -1;
	return action(link, provider, generation, CELL_WDS_START_DEFAULT);
}

int cell_wds_stop(struct cell_link *link, const struct cell_wds_provider *provider, uint64_t generation)
{
	return action(link, provider, generation, CELL_WDS_STOP_OWNED);
}

void wds_status(struct cell_link *link)
{
	cell_mux_status(link);
	struct cell_wds_session *s = &link->session;

	if (!s->provider)
		return;
	if (!same_client(link) || link->status.bearer == PDN_UNKNOWN) {
		wds_lost(link);
		return;
	}
	if (link->status.bearer == PDN_DOWN) {
		if (s->phase != CELL_WDS_STARTING || s->submitted || link->status.reconfigure)
			finish(link, CELL_WDS_ENDED);
		return;
	}
	if (s->transaction && !s->submitted &&
	    !cell_wds_queued(link, s->transaction, s->phase == CELL_WDS_STARTING ?
			     CELL_WDS_START_DEFAULT : CELL_WDS_STOP_OWNED)) {
		wds_lost(link);
		return;
	}
	if (s->phase == CELL_WDS_OWNED && (link->status.reconfigure || link->status.bearer == PDN_SUSPENDED)) {
		s->reconfigured = 1;
		s->first_settings = 0;
	}
	if (s->phase == CELL_WDS_OWNED && s->first_settings &&
	    cell_bearer_state(&link->status) == CELL_BEARER_READY)
		(void)cell_wds_request(link, s->generation);
}

void wds_reply(struct cell_link *link, const QcomQmiMessage *m, int complete)
{
	struct cell_wds_session *s = &link->session;
	int start = s->phase == CELL_WDS_STARTING;

	if (!s->transaction || !s->submitted || s->transaction != m->transaction ||
	    m->message != (start ? CELL_WDS_START_DEFAULT : CELL_WDS_STOP_OWNED))
		return;
	uint32_t n;
	const uint8_t *result = complete ? qcom_qmi_tlv(m, 2, &n) : NULL;

	if (!same_client(link) || !result || n != 4) {
		cell_wds_timeout(link, s->transaction);
		return;
	}
	if (result[0] || result[1] || result[2] || result[3]) {
		finish(link, start ? CELL_WDS_REJECTED : CELL_WDS_UNCERTAIN);
		(void)cell_refresh(link, CELL_WDS);
		return;
	}
	if (!start) {
		finish(link, CELL_WDS_ENDED);
		(void)cell_refresh(link, CELL_WDS);
		return;
	}
	const uint8_t *h = qcom_qmi_tlv(m, 1, &n);

	if (!h || n != 4) {
		cell_wds_timeout(link, s->transaction);
		return;
	}
	uint32_t handle = h[0] | h[1] << 8 | h[2] << 16 | (uint32_t)h[3] << 24;

	if (!handle || handle == UINT32_MAX) {
		cell_wds_timeout(link, s->transaction);
		return;
	}
	s->handle = handle;
	s->phase = CELL_WDS_OWNED;
	s->transaction = s->submitted = 0;
	s->first_settings = 1;
	if (cell_bearer_state(&link->status) == CELL_BEARER_READY)
		wds_status(link);
	else
		(void)cell_refresh(link, CELL_WDS);
}
