/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularMailbox.h"
#include "CellularController.h"
#include <sys/errno.h>

enum { DOWN, INITIALIZING, AVAILABLE, OPENING, LIVE, DRAINING };
enum { MPSS_BELL = CELL_MPSS_IPCC_CLIENT << 16 | CELL_MPSS_IPCC_SIGNAL };
static struct {
	QcomSmem region;
	void (*gate)(uint32_t, int);
	void (*ring)(uint32_t);
	int (*acquire)(void);
	void (*release)(void);
	unsigned state, readers;
	struct cell_controller *controller;
	struct cell_mpss_provider source;
	void (*notify)(void *, uint64_t);
} box;

static int take(unsigned from, unsigned to)
{
	return __atomic_compare_exchange_n(&box.state, &from, to, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

static void set_state(unsigned state)
{
	__atomic_store_n(&box.state, state, __ATOMIC_SEQ_CST);
}

static unsigned state(void)
{
	return __atomic_load_n(&box.state, __ATOMIC_SEQ_CST);
}

void cell_mailbox_init(const QcomSmem *region, void (*gate)(uint32_t, int), void (*ring)(uint32_t),
		       int (*acquire)(void), void (*release)(void))
{
	if (!region || !region->base || !region->size || !gate || !ring || !take(DOWN, INITIALIZING))
		return;
	box.region = *region;
	box.gate = gate;
	box.ring = ring;
	box.acquire = acquire;
	box.release = release;
	set_state(AVAILABLE);
}

int cell_mailbox_irq(uint32_t id)
{
	if (id != MPSS_BELL)
		return 0;
	/* Pin before looking up the handler. After DRAINING no new reader
	 * can call it, and close waits for every prior invocation to exit. */
	__atomic_add_fetch(&box.readers, 1u, __ATOMIC_SEQ_CST);
	unsigned current = state();
	if (current == LIVE)
		box.notify(box.source.owner, box.source.generation);
	__atomic_sub_fetch(&box.readers, 1u, __ATOMIC_SEQ_CST);
	return current >= OPENING;
}

static int active(void *owner, uint64_t generation)
{
	unsigned current = state();
	return owner == &box && (current == OPENING || current == LIVE) &&
	       box.source.generation == generation && box.source.active(box.source.owner, generation) == 1;
}

static int send_signal(void *owner, uint32_t client, uint32_t signal)
{
	if (client != CELL_MPSS_IPCC_CLIENT || signal != CELL_MPSS_IPCC_SIGNAL || state() != LIVE ||
	    !active(owner, box.source.generation))
		return -1;
	box.ring(MPSS_BELL);
	return 0;
}

static void pump(void *owner)
{
	if (owner == &box && box.source.pump)
		box.source.pump(box.source.owner);
}

static void unbind(void)
{
	box.source = (struct cell_mpss_provider){ 0 };
	box.controller = NULL;
	box.notify = NULL;
	set_state(AVAILABLE);
}

int cell_mailbox_open(struct cell_controller *c, const struct cell_runtime_config *config,
		      void (*notify)(void *, uint64_t), uint8_t *intents, size_t bytes)
{
	if (!c || !c->lock || c->closing || c->leased || c->runtime.platform.owner ||
	    !config || !config->platform.owner || config->platform.generation <= c->runtime.edge.generation ||
	    !intents || bytes < CELL_MPSS_INTENT_BYTES || !config->request_timeout ||
	    !config->platform.active || !notify)
		return EINVAL;
	if (!take(AVAILABLE, OPENING))
		return state() < AVAILABLE ? ENXIO : EBUSY;
	struct cell_runtime_config r = *config;
	box.controller = c;
	box.source = config->platform;
	box.notify = notify;
	r.platform = (struct cell_mpss_provider){
		.owner = &box, .generation = box.source.generation, .smem = box.region,
		.remote_pid = CELL_MPSS_PID, .ipcc_client = CELL_MPSS_IPCC_CLIENT,
		.ipcc_signal = CELL_MPSS_IPCC_SIGNAL, .active = active, .ring = send_signal, .pump = pump
	};
	if (config->prepare_smem && cell_mpss_prepare(&r.platform, box.acquire, box.release)) {
		unbind();
		return EBUSY;
	}
	int error = cell_controller_open(c, &r, intents, bytes);
	if (error) {
		unbind();
		return error;
	}
	set_state(LIVE);
	box.gate(MPSS_BELL, 1);
	/* Catch data already published before enabling this receive signal. */
	c->ops.schedule(c->ops.owner);
	return 0;
}

int cell_mailbox_close(struct cell_controller *c, uint64_t generation)
{
	if (!c || state() < LIVE || box.controller != c || generation != box.source.generation)
		return ESTALE;
	if (take(LIVE, DRAINING))
		box.gate(MPSS_BELL, 0);
	if (__atomic_load_n(&box.readers, __ATOMIC_SEQ_CST))
		return EBUSY;
	cell_controller_close(c, generation);
	unbind();
	return 0;
}
