/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularVoice.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define OK 2, 4, 0, 0, 0, 0, 0
static const uint8_t ok[] = { OK }, id[] = { OK, 0x10, 1, 0, 7 };
static const uint8_t rejected[] = { 2, 4, 0, 1, 0, 0x12, 0 };
static const uint8_t idle[] = { 1, 1, 0, 0 };
static const uint8_t query_idle[] = { OK, 0x10, 1, 0, 0 };
static const uint8_t incoming[] = { 1, 8, 0, 1, 7, CALL_INCOMING, 2, 2, CALL_LTE, 0, 0 };
static const uint8_t active[] = { 1, 8, 0, 1, 7, CALL_ACTIVE, 2, 2, CALL_LTE, 0, 0 };
static const struct cell_status ready = {
	.source = { [CELL_UIM] = CELL_VALID, [CELL_NAS] = CELL_VALID,
		    [CELL_IMSA] = CELL_VALID, [CELL_IMS_REG] = CELL_VALID },
	.sim = SIM_READY, .serving = { .registration = REG_REGISTERED, .radios = RAT_LTE },
	.ims.voice = IMS_AVAILABLE, .ims_registration.state = IMS_REGISTERED
};

static void service(void)
{
	struct cell_status s = ready;
	struct cell_voice_capability c = cell_voice_service(&s);
	assert(c.ims && c.registered && !c.circuit);
	s.ims.voice = IMS_LIMITED;
	c = cell_voice_service(&s);
	assert(!c.ims && c.voice == IMS_LIMITED && c.registration == IMS_REGISTERED);
	s.source[CELL_IMSA] = CELL_STALE;
	c = cell_voice_service(&s);
	assert(!c.ims && c.voice == IMS_UNKNOWN && c.registration == IMS_REGISTERED);
	s = ready;
	s.source[CELL_IMS_REG] = CELL_OFFLINE;
	c = cell_voice_service(&s);
	assert(!c.ims && c.registration == IMS_REG_UNKNOWN && c.voice == IMS_AVAILABLE);
	s.serving.packet = PS_ATTACHED;
	s.serving.radios = RAT_UMTS;
	assert(!cell_voice_service(&s).circuit);
	s.serving.circuit = PS_ATTACHED;
	assert(cell_voice_service(&s).circuit);
	s.serving.radios = RAT_NR | RAT_LTE;
	assert(!cell_voice_service(&s).circuit);
	s = ready;
	s.serving.circuit = PS_ATTACHED;
	s.serving.radios = RAT_GSM;
	s.sim = SIM_NOT_READY;
	c = cell_voice_service(&s);
	assert(!c.registered && !c.circuit && !c.ims);
}

static void dial(void)
{
	/* NANPA reserved fictional block, no transport. */
	static const char number[] = "+12025550123";
	struct cell_status s = ready;
	struct cell_voice v = { 0 };
	struct cell_voice_request r;
	assert(!cell_voice_dial(&v, &s, number, 12, 1, 1, &r));
	assert(cell_voice_watch(&v, 1, 1, &r));
	assert(r.message == 3 && r.length == 4 && !memcmp(r.body, (uint8_t[]){ 0x13, 1, 0, 1 }, 4));
	assert(cell_voice_reply(&v, 1, 3, ok, sizeof ok) == CELL_VOICE_ACCEPTED);
	assert(!v.valid && cell_voice_refresh(&v, 2, &r) && !r.length && r.message == 0x2f);
	assert(cell_voice_reply(&v, 2, 0x2f, query_idle, sizeof query_idle) == CELL_VOICE_ACCEPTED);
	assert(v.valid && !v.count && !v.blocked);
	s.ims_registration.state = IMS_REGISTERING;
	assert(!cell_voice_dial(&v, &s, number, 12, 1, 3, &r));
	s = ready;
	assert(!cell_voice_dial(&v, &s, number, 12, 0, 3, &r));
	const char *bad[] = { "", "12345678", "+01234567", "+112", "+86110", "+1202555*123", "+1234567890123456" };
	for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++)
		assert(!cell_voice_dial(&v, &s, bad[i], strlen(bad[i]), 1, 3, &r));
	assert(!cell_voice_dial(&v, &s, "+1202\0" "550123", 12, 1, 3, &r));
	assert(cell_voice_dial(&v, &s, number, 12, 1, 3, &r));
	assert(!v.valid && r.message == 0x20 && r.transaction == 3 && r.length == 15);
	assert(!memcmp(r.body, (uint8_t[]){ 1, 12, 0 }, 3) && !memcmp(r.body + 3, number, 12));
	assert(!cell_voice_dial(&v, &s, number, 12, 1, 4, &r));
	assert(cell_voice_reply(&v, 3, 0x21, id, sizeof id) == CELL_VOICE_IGNORED);
	assert(cell_voice_reply(&v, 4, 0x20, id, sizeof id) == CELL_VOICE_IGNORED);
	assert(cell_voice_reply(&v, 3, 0x20, id, sizeof id) == CELL_VOICE_ACCEPTED);
	assert(v.reply_id == 7 && !v.valid && !v.count);
	assert(!cell_voice_action(&v, v.revision, 7, 0x21, 1, 4, &r));
	assert(cell_voice_update(&v, 0x2e, idle, sizeof idle));
	s.ims.voice = IMS_UNAVAILABLE;
	s.serving.radios = RAT_UMTS;
	s.serving.circuit = PS_ATTACHED;
	assert(cell_voice_dial(&v, &s, number, 12, 1, 4, &r));
	assert(cell_voice_reply(&v, 4, 0x20, ok, sizeof ok) == CELL_VOICE_INVALID);
	assert(!cell_voice_dial(&v, &s, number, 12, 1, 5, &r));
}

static void actions(void)
{
	struct cell_voice v = { 0 };
	struct cell_voice_request r;
	assert(cell_voice_update(&v, 0x2e, incoming, sizeof incoming));
	uint64_t old = v.revision;
	assert(v.valid && v.count == 1 && v.calls[0].id == 7 && v.calls[0].type == CALL_VOICE_IP);
	assert(!cell_voice_action(&v, old, 7, 0x22, 0, 1, &r));
	assert(!cell_voice_action(&v, old, 8, 0x22, 1, 1, &r));
	assert(!cell_voice_action(&v, old, 7, 0x20, 1, 1, &r));
	assert(cell_voice_update(&v, 0x2e, idle, sizeof idle));
	assert(cell_voice_update(&v, 0x2e, incoming, sizeof incoming));
	assert(!cell_voice_action(&v, old, 7, 0x22, 1, 1, &r));
	assert(cell_voice_action(&v, v.revision, 7, 0x22, 1, 1, &r));
	assert(r.message == 0x22 && r.length == 4 && !memcmp(r.body, (uint8_t[]){ 1, 1, 0, 7 }, 4));
	assert(cell_voice_update(&v, 0x2e, active, sizeof active));
	assert(cell_voice_reply(&v, 1, 0x22, ok, sizeof ok) == CELL_VOICE_ACCEPTED);
	assert(v.valid && v.calls[0].state == CALL_ACTIVE);
	struct cell_status network = ready;
	assert(!cell_voice_path_for_call(&v, &network, v.revision, 7));
	network.ims.voice_access = ACCESS_WWAN;
	network.ims_registration.access = ACCESS_WLAN;
	network.serving.packet = PS_ATTACHED;
	assert(!cell_voice_service(&network).ims);
	network.ims_registration.access = ACCESS_WWAN;
	assert(cell_voice_path_for_call(&v, &network, v.revision, 7) == CELL_MEDIA_VOLTE);
	assert(!cell_voice_path_for_call(&v, &network, v.revision - 1, 7));
	network.serving.radios = RAT_NR;
	assert(!cell_voice_path_for_call(&v, &network, v.revision, 7));
	network.serving.radios = RAT_UMTS;
	network.serving.circuit = PS_ATTACHED;
	struct cell_voice cs = v;
	cs.calls[0].type = CALL_VOICE;
	cs.calls[0].mode = CALL_UMTS;
	assert(cell_voice_path_for_call(&cs, &network, cs.revision, 7) == CELL_MEDIA_CIRCUIT);
	cs.calls[0].state = CALL_HELD;
	assert(!cell_voice_path_for_call(&cs, &network, cs.revision, 7));
	assert(!cell_voice_action(&v, v.revision, 7, 0x22, 1, 2, &r));
	assert(cell_voice_action(&v, v.revision, 7, 0x21, 1, 2, &r));
	assert(r.message == 0x21 && r.body[3] == 7 && !v.valid);
	uint8_t wrong[] = { OK, 0x10, 1, 0, 8 };
	assert(cell_voice_reply(&v, 2, 0x21, wrong, sizeof wrong) == CELL_VOICE_INVALID);
	assert(cell_voice_refresh(&v, 3, &r));
	assert(cell_voice_update(&v, 0x2e, incoming, sizeof incoming));
	assert(cell_voice_reply(&v, 3, 0x2f, query_idle, sizeof query_idle) == CELL_VOICE_SUPERSEDED);
	assert(v.valid && v.count == 1 && v.calls[0].state == CALL_INCOMING);
	assert(cell_voice_action(&v, v.revision, 7, 0x22, 1, 4, &r));
	assert(cell_voice_expire(&v, 3) == CELL_VOICE_IGNORED && v.waiting == 4);
	assert(cell_voice_expire(&v, 4) == CELL_VOICE_EXPIRED);
	assert(cell_voice_reply(&v, 4, 0x22, id, sizeof id) == CELL_VOICE_IGNORED && !v.valid);
	assert(cell_voice_refresh(&v, 5, &r));
	assert(cell_voice_reply(&v, 5, 0x2f, rejected, sizeof rejected) == CELL_VOICE_REFUSED && v.error == 0x12);
	assert(cell_voice_update(&v, 0x2e, incoming, sizeof incoming));
	old = v.revision;
	cell_voice_reset(&v);
	assert(cell_voice_update(&v, 0x2e, incoming, sizeof incoming));
	assert(!cell_voice_action(&v, old, 7, 0x22, 1, 6, &r));
}

static void status(void)
{
	struct cell_voice v = { 0 };
	struct cell_voice_request r;
	uint8_t calls[] = { 1, 15, 0, 2, 1, CALL_HELD, 0, 1, CALL_GSM, 0, 0,
			    2, CALL_WAITING, 2, 2, CALL_LTE, 0, 0 };
	assert(cell_voice_update(&v, 0x2e, calls, sizeof calls) && v.count == 2);
	assert(cell_voice_action(&v, v.revision, 2, 0x22, 1, 1, &r));
	assert(cell_voice_reply(&v, 1, 0x22, ok, sizeof ok) == CELL_VOICE_ACCEPTED);
	calls[11] = 1;
	assert(!cell_voice_update(&v, 0x2e, calls, sizeof calls) && !v.valid && !v.count);
	calls[11] = 2;
	calls[6] = 9;
	assert(cell_voice_update(&v, 0x2e, calls, sizeof calls) && v.blocked && v.count == 1);
	assert(!cell_voice_action(&v, v.revision, 2, 0x22, 1, 2, &r));
	calls[6] = 0;
	calls[9] = 1;
	assert(cell_voice_update(&v, 0x2e, calls, sizeof calls) && v.blocked);
	for (size_t n = 0; n < sizeof calls; n++)
		assert(!cell_voice_update(&v, 0x2e, calls, n) && !v.valid);
	const uint8_t duplicate[] = { 1, 1, 0, 0, 1, 1, 0, 0 };
	assert(!cell_voice_update(&v, 0x2e, duplicate, sizeof duplicate));
	assert(cell_voice_refresh(&v, 2, &r));
	assert(cell_voice_reply(&v, 2, 0x2f, ok, sizeof ok) == CELL_VOICE_INVALID && !v.valid);
}

int main(void)
{
	service();
	dial();
	actions();
	status();
	puts("cellular: ordinary VOICE controls, call snapshots and IMS/CS availability passed");
}
