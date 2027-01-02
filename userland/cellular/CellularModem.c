/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularModem.h"
#include "CellularMailbox.h"
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <sys/errno.h>

/* Same interrupt/wait handoff as Sm8750Adsp.cpp waitEvents(), with
 * a separate thread for MPSS. The DSP interrupt thread never calls DLIL. */
enum { POLL = 1, QUIESCE = 2, STOP = 4, RETRY_MS = 1000 };

static uint64_t milliseconds(void)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000u;
}

static void wake_owner(struct cell_modem *m, unsigned bits)
{
	__atomic_fetch_or(&m->pending, bits, __ATOMIC_RELEASE);
	thread_wakeup_prim((event_t)(uintptr_t)&m->pending, FALSE, THREAD_AWAKENED);
}

static int current(struct cell_modem *m, uint64_t generation)
{
	return m && generation && __atomic_load_n(&m->generation, __ATOMIC_ACQUIRE) == generation;
}

void cell_modem_signal(struct cell_modem *m, uint64_t generation)
{
	if (current(m, generation))
		wake_owner(m, POLL);
}

void cell_modem_sleep(struct cell_modem *m, uint64_t generation)
{
	if (current(m, generation)) {
		__atomic_store_n(&m->sleep_requested, 1u, __ATOMIC_RELEASE);
		wake_owner(m, QUIESCE);
	}
}

void cell_modem_wake(struct cell_modem *m, uint64_t generation)
{
	if (current(m, generation)) {
		__atomic_store_n(&m->sleep_requested, 0u, __ATOMIC_RELEASE);
		wake_owner(m, POLL);
	}
}

void cell_modem_stop(struct cell_modem *m, uint64_t generation)
{
	if (current(m, generation))
		wake_owner(m, STOP);
}

static void wait_for_work(struct cell_modem *m, uint64_t ms)
{
	if (!ms || __atomic_load_n(&m->pending, __ATOMIC_ACQUIRE))
		return;
	event_t key = (event_t)(uintptr_t)&m->pending;
	if (ms == UINT64_MAX) {
		assert_wait(key, THREAD_UNINT);
	} else {
		uint64_t deadline;
		clock_interval_to_deadline(ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms, kMillisecondScale, &deadline);
		assert_wait_deadline(key, THREAD_UNINT, deadline);
	}
	if (__atomic_load_n(&m->pending, __ATOMIC_ACQUIRE))
		clear_wait(current_thread(), THREAD_AWAKENED);
	else
		(void)thread_block(THREAD_CONTINUE_NULL);
}

static void schedule_owner(void *owner)
{
	wake_owner(owner, POLL);
}

static void interrupt(void *owner, uint64_t generation)
{
	cell_modem_signal(owner, generation);
}

static int active(void *owner, uint64_t generation)
{
	struct cell_modem *m = owner;
	struct cell_mpss_provider *p = &m->config.runtime.platform;
	return current(m, generation) && p->active(p->owner, generation) == 1;
}

static void pump(void *owner)
{
	struct cell_modem *m = owner;
	struct cell_mpss_provider *p = &m->config.runtime.platform;
	if (p->pump)
		p->pump(p->owner);
}

static errno_t acquire(void *owner, const struct cell_ip_settings *ip, struct cell_controller_port *port)
{
	struct cell_modem *m = owner;
	errno_t error = m->config.acquire(m->config.owner, ip, port);
	if (!error && (!port->ipa.event_count || !cell_ipa_separate(&port->ipa, m, sizeof *m))) {
		m->config.release(m->config.owner, ip->generation);
		return EINVAL;
	}
	return error;
}

static void release(void *owner, uint64_t generation)
{
	struct cell_modem *m = owner;
	m->config.release(m->config.owner, generation);
}

static void report(struct cell_modem *m, enum cell_modem_state state, errno_t error)
{
	void (*changed)(void *, uint64_t, enum cell_modem_state, errno_t) = m->config.changed;
	void *owner = m->config.owner;
	uint64_t gen = m->generation;
	__atomic_store_n(&m->state, state, __ATOMIC_RELEASE);
	changed(owner, gen, state, error);
}

static errno_t run(struct cell_modem *m)
{
	struct cell_controller *c = &m->controller;
	struct cell_runtime *r = &c->runtime;
	uint64_t gen = m->generation;
	int stopping = 0, preparing = 0, reconnect = 0;
	errno_t sleep_error = 0;
	report(m, CELL_MODEM_RUNNING, 0);
	for (;;) {
		unsigned bits = __atomic_exchange_n(&m->pending, 0, __ATOMIC_ACQ_REL);
		uint64_t now = milliseconds();
		if (!stopping && (bits & STOP)) {
			cell_telephony_offline(c);
			cell_service_pause(&r->service);
			if (r->paused)
				return 0;
			if (!preparing && cell_uplink_disconnect(&r->data, now))
				return EBUSY;
			stopping = 1;
		}
		/* A wake racing a pending sleep must still invalidate old grants,
		 * IP settings and commands before rejoining the network. */
		if (!stopping && (bits & QUIESCE) && !r->paused && !preparing) {
			/* A local reset alone can leave a live PDN that cannot safely
			 * be adopted after wake. Stop only our own verified handle
			 * and wait for the normal WDS response or its deadline. */
			preparing = 1;
			reconnect = r->data.wanted && r->data.config.reconnect && cell_telephony_reconnect(c);
			cell_telephony_sleep(c, 1);
			cell_service_pause(&r->service);
			sleep_error = cell_uplink_disconnect(&r->data, now) ? EBUSY : 0;
		}
		if (!stopping && preparing && (sleep_error ||
		    (r->data.phase != CELL_LINK_STOP && r->data.phase != CELL_LINK_START))) {
			if (!sleep_error && r->data.phase != CELL_LINK_IDLE)
				sleep_error = EIO;
			cell_controller_sleep(c, gen);
			r->data.wanted = !sleep_error && reconnect && cell_telephony_reconnect(c);
			preparing = 0;
			report(m, CELL_MODEM_ASLEEP, sleep_error);
		}
		if (r->paused && !__atomic_load_n(&m->sleep_requested, __ATOMIC_ACQUIRE)) {
			if (cell_controller_wake(c, gen, now))
				return ENETDOWN;
			report(m, CELL_MODEM_RUNNING, 0);
		}
		enum cell_mpss_state state = cell_controller_poll(c, gen, now);
		if (state == CELL_MPSS_ERROR)
			return ENETDOWN;
		if (stopping) {
			if (r->data.phase == CELL_LINK_IDLE)
				return 0;
			if (r->data.phase != CELL_LINK_STOP && r->data.phase != CELL_LINK_START)
				return EIO;
		}
		if (!stopping && preparing && r->data.phase != CELL_LINK_STOP && r->data.phase != CELL_LINK_START)
			continue;
		uint64_t timeout = cell_runtime_delay(r, milliseconds());
		if (state == CELL_MPSS_BLOCKED && timeout > RETRY_MS)
			timeout = RETRY_MS;
		wait_for_work(m, timeout);
	}
}

static void worker(void *owner, wait_result_t reason)
{
	(void)reason;
	struct cell_modem *m = owner;
	struct cell_controller *c = &m->controller;
	struct cell_controller_ops ops = { m, schedule_owner, acquire, release };
	struct cell_runtime_config config = m->config.runtime;
	uint64_t gen = m->generation;
	config.platform.owner = m;
	config.platform.active = active;
	config.platform.pump = pump;
	errno_t error = cell_controller_start(c, &ops);
	if (!error) {
		error = cell_telephony_register(c, &config, &m->config.policy);
		if (!error)
			error = cell_mailbox_open(c, &config, interrupt, m->intents, sizeof m->intents);
		if (!error) {
			error = run(m);
			while (cell_mailbox_close(c, gen) == EBUSY) {
				__atomic_exchange_n(&m->pending, 0, __ATOMIC_ACQ_REL);
				wait_for_work(m, 1);
			}
		}
		report(m, CELL_MODEM_DRAINING, error);
		/* The owner is still needed by DLIL and socket callbacks here.
		 * A closed control socket or detached ifnet will wake this thread. */
		for (;;) {
			__atomic_exchange_n(&m->pending, 0, __ATOMIC_ACQ_REL);
			errno_t rc = cell_controller_stop(c);
			if (!rc)
				break;
			if (!error && rc != EBUSY)
				error = rc;
			wait_for_work(m, RETRY_MS);
		}
	}
	report(m, CELL_MODEM_CLOSED, error);
}

errno_t cell_modem_start(struct cell_modem *m, const struct cell_modem_config *config)
{
	if (!m || !config || !config->owner || !config->changed || !config->acquire || !config->release ||
	    !config->runtime.platform.owner || !config->runtime.platform.active ||
	    !config->runtime.platform.generation || !config->runtime.request_timeout ||
	    !config->runtime.data.timeout || !config->runtime.data.provider ||
	    !config->runtime.data.provider->owner || !config->runtime.data.provider->approve ||
	    config->runtime.consumer.owner)
		return EINVAL;
	unsigned prev = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
	if ((prev != CELL_MODEM_IDLE && prev != CELL_MODEM_CLOSED) ||
	    config->runtime.platform.generation <= __atomic_load_n(&m->generation, __ATOMIC_ACQUIRE) ||
	    !__atomic_compare_exchange_n(&m->state, &prev, CELL_MODEM_OPENING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		return EBUSY;
	m->config = *config;
	m->grant = *config->runtime.data.provider;
	m->config.runtime.data.provider = &m->grant;
	__atomic_store_n(&m->pending, POLL, __ATOMIC_RELEASE);
	__atomic_store_n(&m->sleep_requested, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&m->generation, config->runtime.platform.generation, __ATOMIC_RELEASE);
	thread_t thread;
	if (kernel_thread_start(worker, m, &thread) != KERN_SUCCESS) {
		__atomic_store_n(&m->state, CELL_MODEM_CLOSED, __ATOMIC_RELEASE);
		return EAGAIN;
	}
	thread_deallocate(thread);
	return 0;
}
