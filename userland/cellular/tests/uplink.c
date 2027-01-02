/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularUplink.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

void exercise_ipa(struct cell_link *link, uint64_t generation);
static struct cell_link link;
static struct cell_wda wda;
static struct cell_uplink u;
static QcomQrtr peer;
static uint8_t wire[96];
static unsigned bytes, approvals, attached, removed;
enum { LOCAL = 7, PEER = 9, BASE = 60, WDS = 80, WDA = 81, WDAPORT = 70 };
static int output(void *arg, const uint8_t *packet, uint32_t n)
{
	(void)arg;
	assert(n <= sizeof wire);
	memcpy(wire, packet, n);
	bytes = n;
	return 0;
}

static int input(void *arg, const uint8_t *packet, uint32_t n)
{
	(void)arg;
	return cell_receive(&link, packet, n);
}

static int allow(void *owner, enum cell_wds_action command, uint64_t generation)
{
	assert(owner == &link && generation == u.generation);
	assert(command == 0xa2 || command == 0x4d || command == 0x20 || command == 0x21);
	approvals++;
	return 1;
}

static int configure(void *owner, const struct cell_ip_settings *ip)
{
	assert(owner == &link && cell_map_active(&link, ip->generation));
	assert(ip->address[3] == 7 && ip->prefix == 24 && ip->dns_mask == 1 && ip->has_gateway);
	assert(link.map.rx.bytes == 8192 && link.map.tx.packets == 1);
	attached++;
	return 0;
}

static void revoke(void *owner, uint64_t gen)
{
	assert(owner == &link && !cell_map_active(&link, gen));
	removed++;
}

static void status(unsigned state, unsigned flag)
{
	uint8_t msg[] = { 4,0,0,0x22,0,5,0,1,2,0,state,flag };
	assert(!qcom_qrtr_send_data(&peer, WDS, LOCAL, BASE + CELL_WDS, msg, sizeof msg));
}

static void reply(unsigned command, const uint8_t *data, size_t n)
{
	const uint8_t *qmi = wire + QCOM_QRTR_HEADER;
	uint8_t m[128] = { 2,qmi[1],qmi[2],command,0,n,0 };
	assert(wire[4] == QCOM_QRTR_DATA && qmi[3] == command && n <= sizeof m - 7);
	if (wire[28] == WDS && command != 0x2d && command != 0x22)
		assert(!cell_wds_submitted(&link, qmi[1] | qmi[2] << 8, command));
	memcpy(m + 7, data, n);
	assert(!qcom_qrtr_send_data(&peer, wire[28], LOCAL, wire[12], m, n + 7));
}

#define U(tag, n) tag,4,0,(n)&255,(n)>>8,0,0
static const uint8_t success[] = { U(2,0) };
static void settings(uint64_t now)
{
	const uint8_t ip[] = { U(2,0),0x2b,1,0,4,U(0x29,1500),0x1e,4,0,7,2,0,192,
		0x21,4,0,0,255,255,255,0x20,4,0,1,2,0,192,0x15,4,0,2,2,0,192 };
	const uint8_t format[] = { U(2,0),0x10,1,0,0,U(0x11,2),U(0x12,5),U(0x13,5),
		U(0x15,4),U(0x16,8192),U(0x17,2),U(0x18,4096),U(0x1a,0),0x1b,1,0,0 };
	reply(0x2d, ip, sizeof ip);
	assert(cell_uplink_step(&u, now) == CELL_LINK_FORMAT);
	reply(0x21, format, sizeof format);
	assert(cell_uplink_step(&u, now) == CELL_LINK_CONFIGURING);
	assert(cell_uplink_configured(&u, u.generation - 1, 1) < 0);
	assert(!cell_uplink_configured(&u, u.generation, 1));
}

static void start(uint64_t now)
{
	const uint8_t handle[] = { U(2,0),U(1,77) };
	assert(cell_uplink_step(&u, now) == CELL_LINK_BIND);
	reply(0xa2, success, sizeof success);
	assert(cell_uplink_step(&u, now) == CELL_LINK_FAMILY);
	reply(0x4d, success, sizeof success);
	assert(cell_uplink_step(&u, now) == CELL_LINK_START);
	reply(0x20, handle, sizeof handle);
	status(PDN_UP, 0);
	settings(now);
}

int main(void)
{
	const uint32_t ids[CELL_SOURCES] = { 1,2,3,4,5 };
	const struct cell_wds_provider p = { &link, allow };
	const struct cell_uplink_config c = { .provider = &p, .target = { 4,5,9,CELL_MAP_IPV4 },
		.rx = { 8192,4,CELL_MAP_ALIGN4 }, .tx = { 4096,1,CELL_MAP_ALIGN4 },
		.timeout = 20, .reconnect = 3, .configure = configure, .revoke = revoke };
	assert(!cell_start(&link, output, NULL, LOCAL, BASE, ids));
	assert(!cell_wda_open(&wda, &link, WDAPORT, 6));
	assert(!cell_uplink_open(&u, &link, &c));
	qcom_qrtr_init(&peer, PEER, input, NULL);
	assert(!qcom_qrtr_receive(&peer, wire, bytes));
	assert(!qcom_qrtr_add_service(&peer, CELL_WDA_SERVICE, 6, WDA, NULL, NULL));
	assert(!qcom_qrtr_add_service(&peer, 11, 1, 82, NULL, NULL));
	assert(!qcom_qrtr_add_service(&peer, 3, 2, 83, NULL, NULL));
	assert(!qcom_qrtr_add_service(&peer, 1, 3, WDS, NULL, NULL));
	link.status.sim = SIM_READY;
	link.status.serving.registration = REG_REGISTERED;
	link.status.serving.packet = PS_ATTACHED;
	link.status.source[CELL_UIM] = link.status.source[CELL_NAS] = CELL_VALID;
	link.waiting[CELL_UIM] = link.waiting[CELL_NAS] = 0;
	status(PDN_DOWN, 0);
	assert(cell_uplink_step(&u, 1) == CELL_LINK_IDLE && !approvals);
	assert(!cell_uplink_connect(&u, 1));
	start(2);
	assert(attached == 1 && approvals == 3);
	exercise_ipa(&link, u.generation);
	status(PDN_UP, 1);
	assert(cell_uplink_step(&u, 3) == CELL_LINK_SETTINGS && removed == 1);
	status(PDN_UP, 0);
	assert(cell_uplink_step(&u, 4) == CELL_LINK_SETTINGS && u.generation == 2);
	settings(5);
	status(PDN_DOWN, 0);
	assert(cell_uplink_step(&u, 6) == CELL_LINK_RETRY && removed == 2);
	assert(cell_uplink_step(&u, 8) == CELL_LINK_RETRY && approvals == 3);
	start(9);
	assert(attached == 3 && u.generation == 3);
	assert(!cell_uplink_disconnect(&u, 10) && removed == 3 && approvals == 7);
	reply(0x21, success, sizeof success);
	assert(cell_uplink_step(&u, 10) == CELL_LINK_IDLE);
	status(PDN_DOWN, 0);
	assert(!cell_uplink_connect(&u, 11));
	assert(cell_uplink_step(&u, 12) == CELL_LINK_BIND);
	cell_uplink_suspend(&u);
	assert(!link.mux.transaction && !cell_uplink_wake(&u, 100));
	assert(cell_uplink_step(&u, 101) == CELL_LINK_DISCOVERY && link.waiting[CELL_UIM]);
	assert(cell_uplink_step(&u, 121) == CELL_LINK_FAILED && approvals == 8);
	cell_expire(&link, CELL_UIM, link.waiting[CELL_UIM]);
	assert(link.status.source[CELL_UIM] == CELL_EXPIRED);
	assert(!cell_uplink_connect(&u, 122));
	assert(cell_uplink_step(&u, 122) == CELL_LINK_DISCOVERY && link.waiting[CELL_UIM]);
	cell_expire(&link, CELL_UIM, link.waiting[CELL_UIM]);
	assert(cell_uplink_step(&u, 123) == CELL_LINK_FAILED && approvals == 8);
	cell_uplink_close(&u);
	cell_stop(&link);
	puts("QRTR: MUX, family, owned data, WDA, IP change, reconnect, stop and wake passed");
	return 0;
}
