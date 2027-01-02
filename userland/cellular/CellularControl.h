/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_CONTROL_H
#define SM8750_CELLULAR_CONTROL_H
#include "Cellular.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Additional requests share the owner's existing subscription-bound ports.
 * QRTR clients must not call back into the transport while receiving a frame. */
enum cell_control_event {
	CELL_REPLY, CELL_NOTICE, CELL_LOST, CELL_BAD_REPLY, CELL_UNSENT, CELL_UNCERTAIN
};
enum { CELL_ACTION_BODY = 192, CELL_ACTION_CHANNELS = 3 };
struct cell_action {
	uint16_t tid, message, queued, reserved;
	uint8_t sent;
	uint8_t frame[QCOM_QRTR_HEADER + ((QCOM_QMI_HEADER + CELL_ACTION_BODY + 3u) & ~3u)];
};

struct cell_signal {
	uint8_t lte, nr, nr_rsrq;
	int8_t lte_rssi, lte_rsrq;
	int16_t lte_rsrp, lte_snr, nr_rsrp, nr_snr, nr_quality; /* native NAS units */
};

typedef void (*cell_control_fn)(void *context, enum cell_source source,
			       enum cell_control_event event, const QcomQmiMessage *message);

struct cell_control {
	struct cell_action active[CELL_ACTION_CHANNELS];
	struct cell_signal signal;
	enum cell_result signal_state;
	cell_control_fn notify;
	void *context;
	/* Optional final check when a queued request gets a GLINK TX intent. */
	int (*can_send)(void *context, enum cell_source source, uint16_t tid, uint16_t message);
};

/* Serial owner only. The request ID is for the immediately following submission.
 * No retries: losing a response after acceptance leaves the outcome unknown. */
int cell_control_attach(struct cell_link *link, struct cell_control *control);
uint16_t cell_control_next(struct cell_link *link, enum cell_source source);
int cell_control_submit(struct cell_link *link, enum cell_source source, uint16_t tid,
			uint16_t message, const uint8_t *body, size_t bytes);
void cell_control_expire(struct cell_link *link, enum cell_source source, uint16_t tid);
uint16_t cell_signal_request(struct cell_link *link);

/* Internal QRTR and GLINK hooks. Caller owns all buffers. */
struct cell_action *cell_action_for(struct cell_control *control, unsigned source);
void cell_control_lost(struct cell_link *link, unsigned source);
void cell_control_receive(struct cell_link *link, unsigned source, const QcomQmiMessage *message, int complete);
int cell_control_enqueue(struct cell_link *link, unsigned source, const uint8_t *frame, uint32_t length);
void cell_control_sent(struct cell_action *action);

#ifdef __cplusplus
}
#endif
#endif
