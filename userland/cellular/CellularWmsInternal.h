/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_WMS_INTERNAL_H
#define SM8750_CELLULAR_WMS_INTERNAL_H
#include "CellularWms.h"

/* Noncopyable. Each queue entry consumes an accepted receipt immediately.
 * Do not retain the TPDU or a receive-buffer pointer across poll iterations. */
struct cell_wms_receipt {
	const struct cell_wms *owner;
	uint32_t id;
	uint8_t has_ims, ims;
};
struct cell_wms_notice {
	uint64_t token, time;
	uint32_t index;
	uint8_t storage, has_ims, ims;
};
#ifdef __cplusplus
extern "C" {
#endif
int wms_location(const uint8_t *body, size_t length, struct cell_wms_notice *notice);
int wms_read(struct cell_wms *w, const struct cell_wms_notice *notice, uint16_t tx,
	     struct cell_wms_request *out);
enum cell_wms_result wms_complete(struct cell_wms *w, uint16_t tx, uint16_t message,
				   const uint8_t *body, size_t length, struct cell_wms_event *event);
int wms_take(struct cell_wms *w, const struct cell_wms_event *event, struct cell_wms_receipt *out);
int wms_ack_next(struct cell_wms *w, struct cell_wms_receipt *ack, uint16_t tx,
		 struct cell_wms_request *out);
#ifdef __cplusplus
}
#endif
#endif
