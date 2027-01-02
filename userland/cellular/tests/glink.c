/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Real GLINK FIFO consumer and QRTR endpoints, with in-memory test vectors. */
#include "CellularGlink.h"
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

	assert(!cell_refresh(&client.link, CELL_WDS));
	unsigned last = client.link.waiting[CELL_WDS];
	/* An expired binding still has queued data on the separate endpoint. */
	client.link.map.generation = 9;
	command(QCOM_GLINK_CLOSE, RCID, 0, NULL, 0);
	assert(cell_mpss_drain(&client) == CELL_MPSS_DOWN && !client.query[CELL_WDS].length);
	assert(client.link.status.source[CELL_WDS] == CELL_OFFLINE);
	connect_peer(&peer);
	assert(client.link.map.generation == 9 && !cell_map_active(&client.link, 9));
	assert(client.link.waiting[CELL_WDS] != last && client.link.waiting[CELL_WDS] != tid);
	incoming(NULL, reply, sizeof reply);
	assert(client.link.status.source[CELL_WDS] == CELL_PENDING);
	edge.broken = 1;
	assert(cell_mpss_drain(&client) == CELL_MPSS_ERROR && !client.link.router.send);
	cell_mpss_end(&client);
	assert(!client.channel && !edge.channel[0].client.receive);
	puts("MPSS IPCRTR: fragment, intent pressure, expiry and channel lifecycle passed");
	return 0;
}
