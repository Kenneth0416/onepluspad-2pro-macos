/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularMpssEdge.h"

/* OnePlusOSS oneplus/sm8750_b_16.0.0_oneplus_13:
 * devicetree/qcom/sun.dtsi:2883-2903 (blob bdd96855), IPCC bindings
 * include/dt-bindings/soc/qcom,ipcc.h:11,23 and drivers/rpmsg/
 * qcom_glink_smem.c:35-37,85-86,316-347,382-393. No register addresses. */
enum { DESCRIPTOR = 478, TX_FIFO = 479, RX_FIFO = 480, TX_BYTES = 16384, INTENTS = 10 };

_Static_assert(INTENTS <= QCOM_GLINK_MAX_LOCAL_INTENTS, "insufficient fixed GLINK slots");

static int overlaps(uintptr_t a, size_t an, uintptr_t b, size_t bn)
{
	return a < b ? b - a < an : a - b < bn;
}

static int active(const struct cell_mpss_provider *p)
{
	return p->active && p->active(p->owner, p->generation) == 1;
}

static void kick(void *context)
{
	struct cell_mpss_edge *e = context;
	const struct cell_mpss_provider *p = &e->provider;

#if defined(__aarch64__) && defined(KERNEL)
	/* Publish the local FIFO indices before the platform rings IPCC. */
	__asm__ volatile("dmb oshst" ::: "memory");
#endif
	if (!active(p) || p->ring(p->owner, CELL_MPSS_IPCC_CLIENT, CELL_MPSS_IPCC_SIGNAL))
		e->glink.broken = 1;
}

/* Read the APPS/MPSS private partition exclusively. No global fallback,
 * SMEM allocation, descriptor takeover or ADSP state. RX can appear late. */
static int locate(const QcomSmem *s, QcomGlinkFifo *tx, QcomGlinkFifo *rx)
{
	QcomSmemPartition part;
	uint32_t desc, out, in, bytes, size;

	if (qcom_smem_partition(s, QCOM_SMEM_HOST_APPS, CELL_MPSS_PID, &part) ||
	    qcom_smem_find(s, &part, DESCRIPTOR, &desc, &bytes) || bytes != 32 || (desc & 7) ||
	    qcom_smem_find(s, &part, TX_FIFO, &out, &size) || size != TX_BYTES || (out & 7) ||
	    overlaps(desc, bytes, out, size))
		return -1;
	volatile uint32_t *d = (volatile uint32_t *)(s->base + desc);

	*tx = (QcomGlinkFifo){ &d[1], &d[0], s->base + out, size };
	*rx = (QcomGlinkFifo){ &d[3], &d[2], NULL, 0 };
	int rc = qcom_smem_find(s, &part, RX_FIFO, &in, &size);

	if (rc == QcomSmemMissing)
		return 0;
	if (rc || (in & 7) || (size & 7) || size < 24 || size > UINT32_MAX / 2 ||
	    overlaps(desc, bytes, in, size) || overlaps(out, TX_BYTES, in, size))
		return -1;
	rx->data = s->base + in;
	rx->length = size;
	return 0;
}

static int indices(const QcomGlinkFifo *f)
{
	uint32_t head = *f->head, tail = *f->tail;

	return !((head | tail) & 7) && head < f->length && tail < f->length;
}

int cell_mpss_edge_open(struct cell_mpss_edge *e, const struct cell_mpss_provider *p,
			const struct cell_mpss_route *route, uint8_t *storage, size_t bytes)
{
	if (!e || e->client.channel || !p || !p->owner || !p->ring || p->generation <= e->generation ||
	    p->remote_pid != CELL_MPSS_PID || p->ipcc_client != CELL_MPSS_IPCC_CLIENT ||
	    p->ipcc_signal != CELL_MPSS_IPCC_SIGNAL || !p->smem.base || ((uintptr_t)p->smem.base & 7) ||
	    !route || route->node == QCOM_QRTR_NODE_BROADCAST || !route->first_port ||
	    route->first_port > QCOM_QRTR_PORT_CTRL - CELL_SOURCES ||
	    !storage || bytes < CELL_MPSS_INTENT_BYTES ||
	    overlaps((uintptr_t)storage, CELL_MPSS_INTENT_BYTES, (uintptr_t)e, sizeof *e) ||
	    overlaps((uintptr_t)storage, CELL_MPSS_INTENT_BYTES, (uintptr_t)p->smem.base, p->smem.size) ||
	    overlaps((uintptr_t)e, sizeof *e, (uintptr_t)p->smem.base, p->smem.size) || !active(p))
		return -1;
	QcomGlinkFifo tx, rx;

	if (locate(&p->smem, &tx, &rx) || *tx.head || *tx.tail || *rx.tail || (rx.data && !indices(&rx)))
		return -1;
	e->provider = *p;
	qcom_glink_init(&e->glink, tx, rx, kick, e);
	if (cell_mpss_bind(&e->client, &e->glink, route, storage, INTENTS * 0x800u, INTENTS))
		return -1;

	/* The generic binder initially assigns equal slots. Before any OPEN,
	 * use the board's three fixed groups. QcomGlink advertises and receives
	 * by local[i].size and preserves those slots when the channel reopens. */
	for (unsigned i = 0; i < INTENTS; i++) {
		unsigned size = i < 5 ? 0x800 : i < 8 ? 0x2000 : 0x4400;

		e->client.channel->local[i].data = storage;
		e->client.channel->local[i].size = size;
		storage += size;
	}
	e->generation = p->generation;
	return 0;
}

void cell_mpss_edge_close(struct cell_mpss_edge *e, uint64_t generation)
{
	if (!e || !e->client.channel || generation != e->generation)
		return;
	uint8_t *storage = e->client.channel->storage;

	cell_mpss_end(&e->client);
	__builtin_memset(storage, 0, CELL_MPSS_INTENT_BYTES);
	__builtin_memset(&e->glink, 0, sizeof e->glink);
	e->provider = (struct cell_mpss_provider){ 0 };
}

enum cell_mpss_state cell_mpss_edge_poll(struct cell_mpss_edge *e, uint64_t generation)
{
	if (!e || !e->client.channel || generation != e->generation)
		return CELL_MPSS_ERROR;
	QcomGlink *g = &e->glink;

	if (!active(&e->provider) || g->broken)
		goto lost;
	if (!g->rx.data) {
		QcomGlinkFifo tx, rx;

		if (locate(&e->provider.smem, &tx, &rx) || tx.head != g->tx.head || tx.data != g->tx.data)
			goto lost;
		if (rx.data)
			qcom_glink_set_rx(g, rx.data, rx.length);
	}
	if (!indices(&g->tx) || (g->rx.data && !indices(&g->rx)) || qcom_glink_poll(g) < 0 || g->broken)
		goto lost;
	if (e->client.channel->up && e->client.link.router.send && e->provider.pump)
		e->provider.pump(e->provider.owner);
	enum cell_mpss_state rc = cell_mpss_drain(&e->client);

	if (rc == CELL_MPSS_ERROR || g->broken)
		goto lost;
	return g->retry_pending ? CELL_MPSS_BLOCKED : rc;
lost:
	cell_mpss_edge_close(e, generation);
	return CELL_MPSS_ERROR;
}
