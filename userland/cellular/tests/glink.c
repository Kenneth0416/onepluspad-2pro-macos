/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Real GLINK FIFO consumer and QRTR endpoints, with in-memory test vectors. */
#include "CellularGlink.h"
#include "CellularControl.h"
#include "CellularWda.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static QcomGlink edge;
static struct cell_mpss client;
static const struct cell_mpss_route route = { 7, 60, { 1, 2, 3, 4, 5 } };
static uint8_t tx[4096], rx[256], storage[256];
static uint32_t th, tt, rh, rt;
enum { RCID = 7, PEER = 9, SERVER = 80, INTENT = 2 };

static void put(uint8_t *out, uint32_t v)
{
	for (unsigned i = 0; i < 4; i++)
		out[i] = (uint8_t)(v >> (i * 8));
}

static void command(uint16_t cmd, uint16_t channel, uint32_t arg, const uint8_t *payload, uint32_t n)
{
	uint8_t h[8];

	put(h, cmd | ((uint32_t)channel << 16));
	put(h + 4, arg);
	for (unsigned i = 0; i < sizeof h; i++)
		rx[rh++ % sizeof rx] = h[i];
	for (unsigned i = 0; i < n; i++)
		rx[rh++ % sizeof rx] = payload[i];
	rh = ((rh + 7) & ~7u) % sizeof rx;
	assert(qcom_glink_poll(&edge) == 1);
	assert(rt == rh);
	tt = th;
}

static void fragment(const uint8_t *p, uint32_t n, uint32_t left)
{
	uint8_t data[128];

	assert(n <= sizeof data - 8);
	put(data, n);
	put(data + 4, left);
	memcpy(data + 8, p, n);
	command(left ? QCOM_GLINK_TX_DATA : QCOM_GLINK_TX_DATA_CONT, RCID, 1, data, n + 8);
}

static int incoming(void *context, const uint8_t *frame, uint32_t n)
{
	uint32_t before = client.link.router.rx_packets;

	(void)context;
	assert(n > 13);
	fragment(frame, 13, n - 13);
	assert(client.link.router.rx_packets == before);
	fragment(frame + 13, n - 13, 0);
	assert(client.link.router.rx_packets == before + 1);
	return 0;
}

static const uint8_t *outgoing(unsigned type)
{
	uint32_t before = th;

	assert(cell_mpss_drain(&client) == CELL_MPSS_READY);
	assert(before < th && tx[before] == QCOM_GLINK_TX_DATA && tx[before + 16 + 4] == type);
	tt = th;
	return tx + before + 16;
}

static struct cell_control ctrl;
static struct cell_wda wda;
static unsigned events[CELL_UNCERTAIN + 1];

static void event(void *context, enum cell_source source, enum cell_control_event result,
		  const QcomQmiMessage *message)
{
	assert(context == &client && message);
	assert(source == CELL_WMS || source == CELL_VOICE || source == CELL_NAS);
	events[result]++;
}

static void controls(QcomQrtr *peer)
{
	struct cell_link *l = &client.link;
	uint16_t tid = cell_signal_request(l);
	uint8_t signal[] = { 2, tid, tid >> 8, 0x4f, 0, 28, 0,
		2, 4, 0, 0, 0, 0, 0, 0x14, 6, 0, 188, 244, 152, 255, 130, 0,
		0x17, 4, 0, 150, 255, 128, 0, 0x18, 2, 0, 244, 255 };
	unsigned port = route.first_port + CELL_NAS;

	assert(tid && ctrl.signal_state == CELL_PENDING);
	assert(!qcom_qrtr_send_data(peer, SERVER + 4, route.node, port, signal, sizeof signal));
	assert(ctrl.signal_state == CELL_PENDING); /* not transmitted yet */
	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	assert(outgoing(QCOM_QRTR_DATA)[QCOM_QRTR_HEADER + 3] == 0x4f);
	assert(!qcom_qrtr_send_data(peer, SERVER + 4, route.node, port, signal, sizeof signal));
	assert(ctrl.signal_state == CELL_VALID && ctrl.signal.lte_rsrp == -104);
	assert(ctrl.signal.nr && ctrl.signal.nr_rsrp == -106 && ctrl.signal.nr_quality == -12);
	assert(cell_control_submit(l, CELL_NAS, tid, 0x4f, NULL, 0) < 0);
	assert(!qcom_qrtr_add_service(peer, 5, route.instances[CELL_WMS], SERVER + 5, NULL, NULL));
	cell_expire(l, CELL_WMS, l->waiting[CELL_WMS]);
	uint8_t body[CELL_ACTION_BODY] = { 1, CELL_ACTION_BODY - 3 };
	struct cell_action *a = cell_action_for(&ctrl, CELL_WMS);
	tid = cell_control_next(l, CELL_WMS);
	assert(!cell_control_submit(l, CELL_WMS, tid, 0x20, body, sizeof body));
	assert(a->queued && !a->sent && cell_mpss_drain(&client) == CELL_MPSS_BLOCKED);
	cell_control_expire(l, CELL_WMS, tid);
	assert(!a->queued && events[CELL_UNSENT] == 1);
	tid = cell_control_next(l, CELL_WMS);
	assert(!cell_control_submit(l, CELL_WMS, tid, 0x20, body, sizeof body));
	uint8_t descriptor[8];
	put(descriptor, 256);
	put(descriptor + 4, INTENT + 1);
	command(QCOM_GLINK_INTENT, RCID, 1, descriptor, sizeof descriptor);
	const uint8_t *sent = outgoing(QCOM_QRTR_DATA) + QCOM_QRTR_HEADER;
	assert(a->sent && !a->queued && sent[1] == (uint8_t)tid && sent[5] == sizeof body);
	assert(!memcmp(sent + QCOM_QMI_HEADER, body, sizeof body));
	for (unsigned i = 0; i < sizeof a->frame; i++)
		assert(!a->frame[i]);
	cell_control_expire(l, CELL_WMS, tid);
	assert(events[CELL_UNCERTAIN] == 1 && !a->tid);
}

static void connect_peer(QcomQrtr *peer)
{
	static const uint8_t name[] = "IPCRTR";
	uint8_t intent[8];

	command(QCOM_GLINK_OPEN, RCID, sizeof name, name, sizeof name);
	command(QCOM_GLINK_OPEN_ACK, client.channel->lcid, 0, NULL, 0);
	assert(client.channel->up && cell_mpss_drain(&client) == CELL_MPSS_BLOCKED);
	put(intent, 128);
	put(intent + 4, INTENT);
	command(QCOM_GLINK_INTENT, RCID, 1, intent, sizeof intent);
	const uint8_t *hello = outgoing(QCOM_QRTR_HELLO);

	qcom_qrtr_init(peer, PEER, incoming, NULL);
	assert(!qcom_qrtr_receive(peer, hello, QCOM_QRTR_HEADER + 20));
	assert(client.link.router.hello_received);
	assert(!qcom_qrtr_add_service(peer, 1, route.instances[CELL_WDS], SERVER, NULL, NULL));
	assert(client.link.waiting[CELL_WDS] && cell_mpss_drain(&client) == CELL_MPSS_BLOCKED);
}

static int allow_default(void *owner, enum cell_wds_action action, uint64_t generation)
{
	return owner == &client && generation >= 10 && (action == 0x20 || action == 0x21);
}

static void current_ip(QcomQrtr *peer)
{
	const uint8_t card[] = { 4, 0, 0, 0x32, 0, 32, 0, 0x10, 29, 0,
		0, 0, 255, 255, 255, 255, 255, 255, 1, 1, 0, 0, 0, 0, 1,
		2, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	const uint8_t attached[] = { 4, 0, 0, 0x24, 0, 8, 0, 1, 5, 0, 1, 0, 1, 2, 0 };
	uint8_t up[] = { 4, 0, 0, 0x22, 0, 5, 0, 1, 2, 0, 2, 0 };
	unsigned i = CELL_WDS_SETTINGS;
	uint32_t port = route.first_port + CELL_WDS;

	assert(!qcom_qrtr_add_service(peer, 11, route.instances[CELL_UIM], SERVER + 3, NULL, NULL));
	assert(!qcom_qrtr_send_data(peer, SERVER + 3, route.node, route.first_port + CELL_UIM, card, sizeof card));
	assert(!qcom_qrtr_add_service(peer, 3, route.instances[CELL_NAS], SERVER + 4, NULL, NULL));
	assert(!qcom_qrtr_send_data(peer, SERVER + 4, route.node, route.first_port + CELL_NAS,
				    attached, sizeof attached));
	assert(!qcom_qrtr_send_data(peer, SERVER, route.node, port, up, sizeof up));
	assert(!cell_wds_request(&client.link, 8) && cell_mpss_drain(&client) == CELL_MPSS_BLOCKED);
	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	const uint8_t *get = outgoing(QCOM_QRTR_DATA);

	assert(get[12] == port && get[20] == 14 && get[28] == SERVER && get[QCOM_QRTR_HEADER + 3] == 0x2d);
	uint16_t txid = client.link.waiting[i];
	const uint8_t ip[] = { 2, txid, txid >> 8, 0x2d, 0, 32, 0, 2, 4, 0, 0, 0, 0, 0,
		0x2b, 1, 0, 4, 0x29, 4, 0, 0xdc, 5, 0, 0,
		0x1e, 4, 0, 7, 2, 0, 192, 0x21, 4, 0, 0, 255, 255, 255 };
	assert(!qcom_qrtr_send_data(peer, SERVER, route.node, port, ip, sizeof ip));
	assert(cell_wds_current(&client.link, 8) && client.link.settings.prefix == 24);

	assert(!qcom_qrtr_add_service(peer, CELL_WDA_SERVICE, 0x107, SERVER + 6, NULL, NULL));
	assert(wda.server == SERVER + 6 && wda.link == &client.link);
	assert(!cell_wda_query(&wda, 8, (struct cell_wda_endpoint){ 4, 5 }));
	assert(cell_mpss_drain(&client) == CELL_MPSS_BLOCKED && wda.query.length);
	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	const uint8_t *query = outgoing(QCOM_QRTR_DATA);
	assert(query[12] == 74 && query[28] == SERVER + 6 && query[QCOM_QRTR_HEADER + 3] == 0x21);
	const uint8_t denied[] = { 2, wda.transaction, wda.transaction >> 8, 0x21, 0, 7, 0,
				   2, 4, 0, 1, 0, 1, 0 };
	assert(!qcom_qrtr_send_data(peer, SERVER + 6, route.node, 74, denied, sizeof denied));
	assert(wda.state == CELL_WDA_REFUSED && !wda.transaction);
	assert(!cell_wds_request(&client.link, 9) && client.query[i].length);
	up[sizeof up - 1] = 1;
	assert(!qcom_qrtr_send_data(peer, SERVER, route.node, port, up, sizeof up));
	assert(cell_mpss_drain(&client) == CELL_MPSS_READY && !client.query[i].length);
	assert(client.link.status.source[i] == CELL_STALE && !client.link.settings.mtu);

	/* A different connection arriving before TX cancels the default request. */
	static const struct cell_wds_provider provider = { &client, allow_default };
	up[10] = PDN_DOWN;
	up[11] = 0;
	assert(!qcom_qrtr_send_data(peer, SERVER, route.node, port, up, sizeof up));
	assert(!cell_wds_start(&client.link, &provider, 10));
	assert(cell_mpss_drain(&client) == CELL_MPSS_BLOCKED && !client.link.session.submitted);
	up[10] = PDN_UP;
	assert(!qcom_qrtr_send_data(peer, SERVER, route.node, port, up, sizeof up));
	assert(cell_mpss_drain(&client) == CELL_MPSS_READY && !client.link.session.transaction);
	up[10] = PDN_DOWN;
	assert(!qcom_qrtr_send_data(peer, SERVER, route.node, port, up, sizeof up));
	assert(!cell_wds_start(&client.link, &provider, 11));
	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	const uint8_t *start = outgoing(QCOM_QRTR_DATA);

	assert(start[20] == 7 && start[QCOM_QRTR_HEADER + 3] == 0x20 && client.link.session.submitted);
	up[10] = PDN_UP;
	assert(!qcom_qrtr_send_data(peer, SERVER, route.node, port, up, sizeof up));
	txid = client.link.session.transaction;
	const uint8_t started[] = { 2, txid, txid >> 8, 0x20, 0, 14, 0,
		2, 4, 0, 0, 0, 0, 0, 1, 4, 0, 1, 2, 3, 4 };
	assert(!qcom_qrtr_send_data(peer, SERVER, route.node, port, started, sizeof started));
	assert(client.link.session.phase == CELL_WDS_OWNED && client.query[i].length);
	assert(!cell_wds_stop(&client.link, &provider, 11));
	assert(cell_mpss_drain(&client) == CELL_MPSS_BLOCKED);
	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	const uint8_t *stop = outgoing(QCOM_QRTR_DATA);

	assert(stop[20] == 14 && stop[QCOM_QRTR_HEADER + 3] == 0x21 && client.link.session.submitted);
	assert(!memcmp(stop + QCOM_QRTR_HEADER + 7, started + 14, 7) && !client.query[i].length);
	const uint8_t removed[] = { 4, 0, 0, 0x32, 0, 12, 0, 0x10, 9, 0,
		255, 255, 255, 255, 255, 255, 255, 255, 0 };
	assert(!qcom_qrtr_send_data(peer, SERVER + 3, route.node, route.first_port + CELL_UIM,
				    removed, sizeof removed));
	assert(client.link.status.sim == SIM_ABSENT && !client.link.session.handle && !client.link.session.transaction);
}

int main(void)
{
	QcomQrtr peer;
	struct cell_mpss other = { 0 };
	QcomGlinkFifo output = { &th, &tt, tx, sizeof tx }, input = { &rh, &rt, rx, sizeof rx };

	qcom_glink_init(&edge, output, input, NULL, NULL);
	assert(cell_mpss_bind(&client, &edge, &route, storage, sizeof storage, 0) < 0);
	assert(!cell_mpss_bind(&client, &edge, &route, storage, sizeof storage, 2));
	assert(cell_mpss_bind(&other, &edge, &route, storage, sizeof storage, 2) < 0);
	assert(cell_mpss_drain(&client) == CELL_MPSS_DOWN);
	assert(cell_mpss_wda(&client, &wda, route.first_port, 1) < 0);
	assert(!cell_mpss_wda(&client, &wda, 74, 0x107));
	ctrl.notify = event;
	ctrl.context = &client;
	assert(!cell_mpss_control(&client, &ctrl));
	assert(!cell_mpss_watch_voice(&client, 0x107));
	assert(cell_mpss_watch_voice(&client, 0x107) < 0);
	command(QCOM_GLINK_VERSION_ACK, 1, QCOM_GLINK_FEATURE_INTENT_REUSE, NULL, 0);
	connect_peer(&peer);
	uint16_t tid = client.link.waiting[CELL_WDS];

	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	const uint8_t *get = outgoing(QCOM_QRTR_DATA) + QCOM_QRTR_HEADER;
	assert(get[0] == QCOM_QMI_REQUEST && get[1] == tid && get[3] == 0x22 && !get[5] && !get[6]);
	uint8_t reply[QCOM_QRTR_HEADER + 20] = { 0 };
	const uint8_t qmi[] = { QCOM_QMI_RESPONSE, (uint8_t)tid, 0, 0x22, 0, 11, 0,
				2, 4, 0, 0, 0, 0, 0, 1, 1, 0, 2 };

	put(reply, 1);
	put(reply + 4, QCOM_QRTR_DATA);
	put(reply + 8, PEER);
	put(reply + 12, SERVER);
	put(reply + 16, 1);
	put(reply + 20, sizeof qmi);
	put(reply + 24, route.node);
	put(reply + 28, route.first_port + CELL_WDS);
	memcpy(reply + QCOM_QRTR_HEADER, qmi, sizeof qmi);
	incoming(NULL, reply, sizeof reply);
	assert(client.link.status.source[CELL_WDS] == CELL_VALID && client.link.status.bearer == PDN_UP);
	assert(!cell_refresh(&client.link, CELL_WDS));
	unsigned next = client.link.waiting[CELL_WDS];
	assert(next != tid && cell_mpss_drain(&client) == CELL_MPSS_BLOCKED);
	cell_expire(&client.link, CELL_WDS, (uint16_t)next);
	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	const uint8_t *ack = outgoing(QCOM_QRTR_RESUME_TX);
	assert(ack[QCOM_QRTR_HEADER + 8] == route.first_port + CELL_WDS);
	assert(!client.query[CELL_WDS].length && client.link.status.source[CELL_WDS] == CELL_EXPIRED);

	current_ip(&peer);
	controls(&peer);

	/* One IMSA port, two snapshots, only one remote intent at a time. */
	assert(!qcom_qrtr_add_service(&peer, 33, route.instances[CELL_IMSA], SERVER + 1, NULL, NULL));
	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	uint32_t before = th;
	assert(cell_mpss_drain(&client) == CELL_MPSS_BLOCKED);
	assert(before < th && tx[before + 16 + QCOM_QRTR_HEADER + 3] == 0x21);
	command(QCOM_GLINK_RX_DONE_W_REUSE, RCID, INTENT, NULL, 0);
	const uint8_t *reg = outgoing(QCOM_QRTR_DATA);
	assert(reg[12] == route.first_port + CELL_IMSA && reg[QCOM_QRTR_HEADER + 3] == 0x20);
	assert(!qcom_qrtr_add_service(&peer, 9, 0x107, SERVER + 2, NULL, NULL));
	const uint8_t calls[] = { 4, 0, 0, 0x2e, 0, 11, 0, 1, 8, 0, 1, 1, 3, 2, 1, 4, 0, 0 };
	assert(!qcom_qrtr_send_data(&peer, SERVER + 2, route.node, route.first_port + CELL_VOICE,
				    calls, sizeof calls));
	assert(client.link.status.calls.current == 1);
	assert(!cell_refresh(&client.link, CELL_WDS));
	unsigned last = client.link.waiting[CELL_WDS];
	command(QCOM_GLINK_CLOSE, RCID, 0, NULL, 0);
	assert(cell_mpss_drain(&client) == CELL_MPSS_DOWN && !client.query[CELL_WDS].length);
	assert(client.link.status.source[CELL_WDS] == CELL_OFFLINE);
	assert(!client.link.status.calls.current && !client.link.waiting[CELL_IMS_REG]);
	connect_peer(&peer);
	assert(!qcom_qrtr_add_service(&peer, 9, 0x107, SERVER + 2, NULL, NULL));
	assert(client.link.status.source[CELL_VOICE] == CELL_PENDING && !client.link.status.calls.current);
	assert(client.link.map.generation == 11 && !cell_map_active(&client.link, 11));
	assert(client.link.session.sequence == 3 && !client.link.session.provider);
	assert(client.link.status.source[CELL_WDS_SETTINGS] == CELL_STALE && !client.link.settings.mtu);
	assert(client.link.waiting[CELL_WDS] != last && client.link.waiting[CELL_WDS] != tid);
	incoming(NULL, reply, sizeof reply);
	assert(client.link.status.source[CELL_WDS] == CELL_PENDING);
	edge.broken = 1;
	assert(cell_mpss_drain(&client) == CELL_MPSS_ERROR && !client.link.router.send);
	cell_mpss_end(&client);
	assert(!client.channel && !edge.channel[0].client.receive && !wda.link && !wda.server);
	puts("MPSS IPCRTR: fragment, intent pressure, expiry and channel lifecycle passed");
	return 0;
}
