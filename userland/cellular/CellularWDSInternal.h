/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_WDS_INTERNAL_H
#define SM8750_CELLULAR_WDS_INTERNAL_H
#include "Cellular.h"

void wds_lost(struct cell_link *link);
void wds_status(struct cell_link *link);
void wds_reply(struct cell_link *link, const QcomQmiMessage *message, int complete);
#endif
