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
 * outgoing QMI payloads are shorter, including the WDS filter and Stop. */
struct cell_mpss_frame {
	uint8_t bytes[QCOM_QRTR_HEADER + 5 * sizeof(uint32_t)];
	uint8_t length;
};

struct cell_mpss {
	struct cell_link link;
	struct cell_mpss_route route;
	struct cell_control *control;
	struct cell_wda *wda;
	QcomGlink *edge;
	QcomGlinkChannel *channel;
	struct cell_mpss_frame hello, resume[CELL_VOICE_PORTS], query[CELL_STATUS_COUNT];
	uint32_t voice_instance;
	uint8_t watch_voice, use_settings;
	uint16_t serial, wds_sequence;
	uint64_t map_generation;
};

enum cell_mpss_state { CELL_MPSS_ERROR = -1, CELL_MPSS_DOWN, CELL_MPSS_READY, CELL_MPSS_BLOCKED };

/* The serialized owner supplies its existing MPSS GLINK, ports, subscription
 * and receive buffers. Start with a zeroed, stationary client. No hardware
 * mapping or power-up is performed by this binding. */
int cell_mpss_bind(struct cell_mpss *client, QcomGlink *edge, const struct cell_mpss_route *route,
		   uint8_t *storage, size_t bytes, uint32_t count);
/* Optional, once after bind and before the first poll. Persists over reopen. */
int cell_mpss_wda(struct cell_mpss *client, struct cell_wda *wda, uint32_t port, uint32_t instance);
int cell_mpss_control(struct cell_mpss *client, struct cell_control *control);
int cell_mpss_watch_voice(struct cell_mpss *client, uint32_t instance);
/* Call after each owner qcom_glink_poll(), including writable events, and
 * after cell_refresh() or cell_wds_request(). Inspect link.status on the owner thread. */
enum cell_mpss_state cell_mpss_drain(struct cell_mpss *client);
/* After the owner stops polling, before disposing the edge. QcomGlink
 * holds the owner's receive storage until the edge itself is discarded. */
void cell_mpss_end(struct cell_mpss *client);

#ifdef __cplusplus
}
#endif
#endif
