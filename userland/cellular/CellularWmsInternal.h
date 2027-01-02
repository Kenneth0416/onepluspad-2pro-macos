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
int wms_take(struct cell_wms *w, const struct cell_wms_event *event, struct cell_wms_receipt *out);
int wms_ack_next(struct cell_wms *w, struct cell_wms_receipt *ack, uint16_t tx,
		 struct cell_wms_request *out);
#endif
