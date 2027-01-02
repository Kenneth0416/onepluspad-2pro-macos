/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_GLINK_H
#define SM8750_CELLULAR_GLINK_H

#include "Cellular.h"
#include "QcomGlink.h"

#ifdef __cplusplus
extern "C" {
#endif

struct cell_mpss_route {
	uint32_t node, first_port, instances[CELL_SOURCES];
};

/* QcomQrtr.c control() carries the command and four words. The only
 * outgoing QMI payload here is the shorter, parameterless GET header. */
struct cell_mpss_frame {
	uint8_t bytes[QCOM_QRTR_HEADER + 5 * sizeof(uint32_t)];
	uint8_t length;
};

struct cell_mpss {
	struct cell_link link;
	struct cell_mpss_route route;
	QcomGlink *edge;
	QcomGlinkChannel *channel;
	struct cell_mpss_frame hello, resume[CELL_SOURCES], query[CELL_SOURCES];
	uint16_t serial;
	uint64_t map_generation;
};

enum cell_mpss_state { CELL_MPSS_ERROR = -1, CELL_MPSS_DOWN, CELL_MPSS_READY, CELL_MPSS_BLOCKED };

/* The serialized owner supplies its existing MPSS GLINK, ports, subscription
 * and receive buffers. Start with a zeroed, stationary client. No hardware
 * mapping or power-up is performed by this binding. */
int cell_mpss_bind(struct cell_mpss *client, QcomGlink *edge, const struct cell_mpss_route *route,
		   uint8_t *storage, size_t bytes, uint32_t count);
/* Call after each owner qcom_glink_poll(), including writable events, and
 * after an explicit cell_refresh(). Inspect link.status on the owner thread. */
enum cell_mpss_state cell_mpss_drain(struct cell_mpss *client);
/* After the owner stops polling, before disposing the edge. QcomGlink
 * holds the owner's receive storage until the edge itself is discarded. */
void cell_mpss_end(struct cell_mpss *client);

#ifdef __cplusplus
}
#endif
#endif
