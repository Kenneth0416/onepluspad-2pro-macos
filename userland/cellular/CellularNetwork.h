/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_NETWORK_H
#define SM8750_CELLULAR_NETWORK_H

#include "Cellular.h"
#include <SystemConfiguration/SystemConfiguration.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Supply the data driver's BSD interface for the same subscription.
 * Returns -1 on an unavailable or ambiguous system view. */
/* Temporary state-only sessions have no SCPreferences service. */
int cell_network_service_read(CFStringRef service, CFStringRef name, struct cell_network *network);
int cell_network_read(CFStringRef bsd_name, struct cell_network *network);
enum cell_data cell_macos_data_state(const struct cell_status *status, CFStringRef bsd_name);

/* A NULL snapshot means the current service is ambiguous or unreadable.
 * The snapshot is borrowed for the duration of the callback. */
typedef void (*cell_network_changed)(void *context, const struct cell_network *snapshot);
struct cell_network_watch {
	SCDynamicStoreRef store;
	CFRunLoopSourceRef source;
	CFStringRef name;
	cell_network_changed changed;
	void *context;
	struct cell_network last;
	int seen, valid;
};

/* A zero-initialized stationary watch, started and stopped on one run loop.
 * The first callback is synchronous. Later callbacks report changes only. */
int cell_network_observe(struct cell_network_watch *watch, CFStringRef bsd_name,
			 cell_network_changed changed, void *context);
void cell_network_cancel(struct cell_network_watch *watch);

#ifdef __cplusplus
}
#endif

#endif
