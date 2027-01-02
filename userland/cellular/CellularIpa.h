/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_IPA_H
#define SM8750_CELLULAR_IPA_H
#include "CellularWda.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Kernel provider contract. Only dedicated, empty, coherent GPI queues
 * provisioned for APPS_WAN by the platform. Never accept DMA addresses,
 * channel numbers or memory from a user request. One transfer per event. */
enum { CELL_GSI_ELEMENT = 16 };
struct cell_gsi_queue {
	uint8_t *descriptors, *packets;
	uint64_t ring_iova, pool_iova;
	size_t ring_bytes, pool_bytes;
	uint16_t stride;
	uint8_t channel;
};

enum cell_ipa_layout { CELL_IPA_RAW_MAP = 1, CELL_IPA_STATUS_5_5 };
struct cell_ipa_provider {
	void *owner;
	uint64_t generation;
	struct cell_wda_endpoint endpoint;
	uint32_t mux_id;
	struct cell_gsi_queue tx, rx;
	enum cell_ipa_layout layout;
	uint8_t event_type, destination, alignment;
	/* Confirm a fresh, exclusive pair with base read/write pointers. Hold
	 * all mappings until stop has quiesced DMA and drained completions. */
	int (*leased)(void *owner, uint64_t generation);
	/* For RX, replenish the event ring first. Ring the channel WP low
	 * word supplied by the caller. A failed doorbell is never retried. */
	int (*publish)(void *owner, uint64_t generation, uint8_t channel, uint32_t wp);
	void (*stop)(void *owner, uint64_t generation);
};

typedef int (*cell_ipa_input_fn)(void *owner, uint64_t generation, const uint8_t *map, size_t length);
struct cell_gsi_cursor { unsigned next, done; };
struct cell_ipa {
	struct cell_ipa_provider hw;
	struct cell_gsi_cursor tx, rx;
	struct cell_link *link;
	void *consumer;
	cell_ipa_input_fn input;
	uint8_t running;
};
enum cell_ipa_result {
	CELL_IPA_ERROR = -1, CELL_IPA_OK, CELL_IPA_FULL, CELL_IPA_DROPPED, CELL_IPA_OBSOLETE
};

/* CPU scratch and packet descriptors must never alias an active DMA region. */
int cell_ipa_separate(const struct cell_ipa_provider *hw, const void *cpu, size_t bytes);
int cell_ipa_tx_available(const struct cell_ipa *ipa, uint64_t generation);

/* Serialized with the MAP owner. The platform supplies a stable completed
 * GPI event, never a pointer to a live event ring slot. Stop before unmap. */
int cell_ipa_bind(struct cell_ipa *ipa, struct cell_link *link, const struct cell_ipa_provider *hw,
		  void *consumer, cell_ipa_input_fn input);
enum cell_ipa_result cell_ipa_submit(struct cell_ipa *ipa, uint64_t generation, const uint8_t *map, size_t bytes);
enum cell_ipa_result cell_ipa_complete(struct cell_ipa *ipa, uint64_t generation,
				       const uint8_t event[CELL_GSI_ELEMENT]);
void cell_ipa_stop(struct cell_ipa *ipa, uint64_t generation);
#ifdef __cplusplus
}
#endif
#endif
