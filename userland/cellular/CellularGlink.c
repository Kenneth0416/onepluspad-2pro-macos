/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularGlink.h"
#include "CellularControl.h"
#include "CellularWda.h"

/* Public QRTR v1 header words, as written by QcomQrtr.c emit(). */
enum { VERSION, TYPE, FROM_NODE, FROM_PORT, CONFIRM, PAYLOAD, TO_NODE, TO_PORT };

static uint32_t word(const uint8_t *frame, unsigned index)
{
	const uint8_t *p = frame + index * sizeof(uint32_t);

	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t transaction(const uint8_t *frame)
{
	const uint8_t *qmi = frame + QCOM_QRTR_HEADER;

	return qmi[1] | qmi[2] << 8;
}

/* QMI message bodies, excluding the 7-byte header. See CellularMux.c and CellularWDS.c. */
static int action_size(uint8_t id)
{
	switch (id) {
	case CELL_WDS_BIND_MUX: return 15;
	case CELL_WDS_SET_FAMILY: return 4;
	case CELL_WDS_START_DEFAULT: return 0;
	case CELL_WDS_STOP_OWNED: return 7;
	default: return -1;
	}
}

/* The GLINK callback must finish and return the receive intent before
 * attempting transmission. Preserve one query per outstanding transaction
 * and one acknowledgement per flow (Linux qrtr_tx_resume resets the count). */
static int queue_qrtr(void *context, const uint8_t *frame, uint32_t n)
{
	struct cell_mpss *m = context;
	struct cell_mpss_frame *slot;

	if (n < QCOM_QRTR_HEADER)
		return -1;
	int wda = cell_wda_enqueue(m->link.wda, frame, n);
	if (wda)
		return wda < 0 ? -1 : 0;
	uint32_t type = word(frame, TYPE);
	if (type == QCOM_QRTR_DATA && m->link.control) {
		unsigned source = word(frame, FROM_PORT) - m->route.first_port;
		int queued = cell_control_enqueue(&m->link, source, frame, n);
		if (queued)
			return queued < 0 ? -1 : 0;
	}
	if (n > sizeof m->hello.bytes)
		return -1;
	if (type == QCOM_QRTR_HELLO) {
		slot = &m->hello;
	} else {
		uint32_t i = word(frame, FROM_PORT) - m->route.first_port;

		if (i >= m->link.ports)
			return -1;
		if (type == QCOM_QRTR_RESUME_TX) {
			slot = &m->resume[i];
		} else if (type == QCOM_QRTR_DATA && n >= QCOM_QRTR_HEADER + QCOM_QMI_HEADER &&
			   frame[QCOM_QRTR_HEADER] == QCOM_QMI_REQUEST) {
			/* Queries may share a physical IMSA or WDS port. */
			if (i == CELL_IMSA && m->link.waiting[CELL_IMS_REG] == transaction(frame))
				i = CELL_IMS_REG;
			if (i == CELL_WDS && m->link.waiting[CELL_WDS_SETTINGS] == transaction(frame))
				i = CELL_WDS_SETTINGS;
			uint8_t id = frame[QCOM_QRTR_HEADER + 3];
			int action = i == CELL_WDS && action_size(id) >= 0;
			unsigned bytes = QCOM_QMI_HEADER + (i == CELL_WDS_SETTINGS ? CELL_WDS_FILTER_BYTES :
							    action ? (unsigned)action_size(id) : 0);

			if (word(frame, PAYLOAD) != bytes || n != QCOM_QRTR_HEADER + ((bytes + 3u) & ~3u) ||
			    (action ? !cell_wds_queued(&m->link, transaction(frame), id) :
			     !m->link.waiting[i] || m->link.waiting[i] != transaction(frame)))
				return -1;
			slot = &m->query[i];
		} else {
			return -1;
		}
	}
	__builtin_memcpy(slot->bytes, frame, n);
	slot->length = (uint8_t)n;
	return 0;
}

static void offline(struct cell_mpss *m)
{
	if (m->link.router.send) {
		m->serial = m->link.serial;
		m->wds_sequence = m->link.session.sequence;
		m->map_generation = m->link.map.generation;
		m->use_settings = m->link.status.source[CELL_WDS_SETTINGS] != CELL_OFFLINE;
	}
	cell_stop(&m->link);
	m->hello.length = 0;
	for (unsigned i = 0; i < CELL_VOICE_PORTS; i++)
		m->resume[i].length = 0;
	for (unsigned i = 0; i < CELL_STATUS_COUNT; i++)
		m->query[i] = (struct cell_mpss_frame){ 0 };
}

static void state(void *context, QcomGlinkChannel *channel, int up)
{
	struct cell_mpss *m = context;

	if (channel != m->channel)
		return;
	offline(m);
	if (up && !cell_start(&m->link, queue_qrtr, m, m->route.node, m->route.first_port, m->route.instances)) {
		m->link.serial = m->serial;
		if (m->control)
			cell_control_attach(&m->link, m->control);
		m->link.session.sequence = m->wds_sequence;
		m->link.map.generation = m->map_generation;
		if (m->use_settings)
			m->link.status.source[CELL_WDS_SETTINGS] = CELL_STALE;
		if ((m->watch_voice && cell_watch_voice(&m->link, m->voice_instance)) ||
		    (m->wda && cell_wda_open(m->wda, &m->link, m->wda->port, m->wda->instance))) {
			offline(m);
			return;
		}
	}
}

/* QcomGlink.c handle_data() assembles TX_DATA and TX_DATA_CONT per receive
 * intent. Its storage expires on return. Never retain a pointer to it. */
static void receive(void *context, QcomGlinkChannel *channel, const uint8_t *frame, uint32_t n)
{
	struct cell_mpss *m = context;
	struct cell_link *link = &m->link;

	if (channel != m->channel || !link->router.send || n < QCOM_QRTR_HEADER || word(frame, VERSION) != 1)
		return;
	if (word(frame, TYPE) == QCOM_QRTR_DATA) {
		uint32_t i = word(frame, TO_PORT) - link->first_port;

		uint32_t server = i < link->ports ? link->remote[i] : 0;
		if (link->wda && word(frame, TO_PORT) == link->wda->port)
			server = link->wda->server;
		if (!server || word(frame, TO_NODE) != m->route.node ||
		    word(frame, FROM_NODE) != link->router.remote_node || word(frame, FROM_PORT) != server)
			return;
	}
	if (cell_receive(link, frame, n) < 0)
		return;
	/* A server can disappear and return at the same address in one poll. */
	for (unsigned i = 0; i < CELL_STATUS_COUNT; i++) {
		if (link->remote[i])
			continue;
		if (i < CELL_VOICE_PORTS)
			m->resume[i].length = 0;
		m->query[i] = (struct cell_mpss_frame){ 0 };
	}
}

int cell_mpss_bind(struct cell_mpss *m, QcomGlink *edge, const struct cell_mpss_route *r,
		   uint8_t *storage, size_t bytes, uint32_t count)
{
	static const QcomGlinkClient callbacks = { state, receive };
	static const char name[] = "IPCRTR"; /* Linux net/qrtr/smd.c */

	if (!m || m->channel || !edge || edge->broken || !r || r->node == QCOM_QRTR_NODE_BROADCAST ||
	    !r->first_port || r->first_port > QCOM_QRTR_PORT_CTRL - CELL_SOURCES ||
	    !storage || !count || count > QCOM_GLINK_MAX_LOCAL_INTENTS || bytes % count ||
	    bytes / count < sizeof m->hello.bytes || bytes / count > UINT32_MAX)
		return -1;
	for (unsigned i = 0; i < QCOM_GLINK_MAX_CHANNELS; i++)
		if (edge->channel[i].used && !__builtin_memcmp(edge->channel[i].name, name, sizeof name))
			return -1;
	QcomGlinkChannel *channel = qcom_glink_channel(edge, name, (uint32_t)(bytes / count), count,
						      storage, &callbacks, m, 0);
	if (!channel)
		return -1;
	m->route = *r;
	m->edge = edge;
	m->channel = channel;
	return 0;
}

int cell_mpss_wda(struct cell_mpss *m, struct cell_wda *w, uint32_t port, uint32_t instance)
{
	if (!m || !m->channel || m->channel->up || !w || w->link || m->wda || !port ||
	    port >= QCOM_QRTR_PORT_CTRL || port - m->route.first_port < CELL_VOICE_PORTS)
		return -1;
	w->port = port;
	w->instance = instance;
	m->wda = w;
	return 0;
}

int cell_mpss_control(struct cell_mpss *m, struct cell_control *control)
{
	if (!m || !m->channel || m->channel->up || !control || m->control)
		return -1;
	m->control = control;
	return 0;
}

int cell_mpss_watch_voice(struct cell_mpss *m, uint32_t instance)
{
	if (!m || !m->channel || m->channel->up || m->watch_voice ||
	    m->route.first_port > QCOM_QRTR_PORT_CTRL - CELL_VOICE_PORTS)
		return -1;
	m->voice_instance = instance;
	m->watch_voice = 1;
	return 0;
}

static enum cell_mpss_state transmit(struct cell_mpss *m, struct cell_mpss_frame *slot)
{
	if (!slot->length)
		return CELL_MPSS_READY;
	int rc = qcom_glink_send(m->edge, m->channel, slot->bytes, slot->length);

	if (rc == QcomGlinkAgain)
		return CELL_MPSS_BLOCKED;
	if (rc != QcomGlinkOk) {
		offline(m);
		return CELL_MPSS_ERROR;
	}
	slot->length = 0;
	return CELL_MPSS_READY;
}

enum cell_mpss_state cell_mpss_drain(struct cell_mpss *m)
{
	if (!m || !m->channel)
		return CELL_MPSS_ERROR;
	if (m->edge->broken) {
		offline(m);
		return CELL_MPSS_ERROR;
	}
	if (!m->channel->up)
		return CELL_MPSS_DOWN;
	if (!m->link.router.send || cell_flush(&m->link))
		return CELL_MPSS_ERROR;
	enum cell_mpss_state rc = transmit(m, &m->hello);

	/* A timeout, indication or service replacement can supersede a queued GET.
	 * Send flow control before any new query on the same connection. */
	for (unsigned pass = 0; pass < 2 && rc == CELL_MPSS_READY; pass++)
		for (unsigned i = 0; i < (pass ? CELL_STATUS_COUNT : m->link.ports) && rc == CELL_MPSS_READY; i++) {
			struct cell_mpss_frame *slot = pass ? &m->query[i] : &m->resume[i];

			if (!slot->length)
				continue;
			uint8_t id = pass ? slot->bytes[QCOM_QRTR_HEADER + 3] : 0;
			int action = i == CELL_WDS && action_size(id) >= 0;
			uint16_t tid = pass ? transaction(slot->bytes) : 0;

			if (word(slot->bytes, TO_NODE) != m->link.router.remote_node ||
			    word(slot->bytes, TO_PORT) != m->link.remote[i] ||
			    (action ? !cell_wds_queued(&m->link, tid, id) : pass && tid != m->link.waiting[i])) {
				*slot = (struct cell_mpss_frame){ 0 };
				continue;
			}
			rc = transmit(m, slot);
			if (action && rc == CELL_MPSS_READY) {
				*slot = (struct cell_mpss_frame){ 0 };
				if (cell_wds_submitted(&m->link, tid, id)) {
					offline(m);
					return CELL_MPSS_ERROR;
				}
			}
		}
	for (unsigned i = 0; m->link.control && rc == CELL_MPSS_READY && i < m->link.ports; i++) {
		struct cell_action *a = cell_action_for(m->link.control, i);
		if (!a || !a->queued)
			continue;
		if (word(a->frame, TO_NODE) != m->link.router.remote_node ||
		    word(a->frame, TO_PORT) != m->link.remote[i]) {
			cell_control_lost(&m->link, i);
			continue;
		}
		struct cell_control *c = m->link.control;
		if (c->can_send && c->can_send(c->context, (enum cell_source)i, a->tid, a->message) != 1) {
			cell_control_expire(&m->link, (enum cell_source)i, a->tid);
			continue;
		}
		int sent = qcom_glink_send(m->edge, m->channel, a->frame, a->queued);
		if (sent == QcomGlinkAgain)
			return CELL_MPSS_BLOCKED;
		if (sent != QcomGlinkOk) {
			offline(m);
			return CELL_MPSS_ERROR;
		}
		cell_control_sent(a);
	}
	if (rc == CELL_MPSS_READY && m->link.wda) {
		rc = cell_wda_drain(m->link.wda, m);
		if (rc == CELL_MPSS_ERROR)
			offline(m);
	}
	return rc;
}

void cell_mpss_end(struct cell_mpss *m)
{
	if (m && m->channel) {
		offline(m);
		m->channel->client = (QcomGlinkClient){ 0 };
		m->channel->context = NULL;
		m->watch_voice = 0;
		m->control = NULL;
		m->wda = NULL;
		m->use_settings = 0;
		m->voice_instance = 0;
		m->channel = NULL;
		m->edge = NULL;
	}
}
