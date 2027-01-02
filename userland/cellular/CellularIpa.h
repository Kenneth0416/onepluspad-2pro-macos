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

struct cell_gsi_events {
	uint8_t *records;
	uint64_t iova;
	size_t bytes;
	uint8_t id;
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
	/* Optional coherent GPI event rings. Count 1 is shared, count 2 is
	 * TX then RX. Count 0 leaves event consumption with the platform.
	 * Return a stable full pointer. On prime, credit must program the
	 * event doorbell high word before the low word. */
	struct cell_gsi_events events[2];
	uint8_t event_count;
	int (*read_rp)(void *owner, uint64_t generation, uint8_t id, uint64_t *rp);
	int (*credit)(void *owner, uint64_t generation, uint8_t id, uint64_t wp, int prime);
	/* Exclusive alternative to publish/read_rp/credit. GSI 5.5 only.
	 * Kernel-mapped Device memory at gsi-base + 0x14000, at least
	 * 0x11000 bytes, APPS EE0. Never supplied by a user client. The
	 * platform still owns IRQ delivery, power, DMA and lease teardown. */
	volatile uint32_t *ee0;
	size_t ee0_bytes;
};

typedef int (*cell_ipa_input_fn)(void *owner, uint64_t generation, const uint8_t *map, size_t length);
struct cell_gsi_cursor { unsigned next, done; };
struct cell_ipa {
	struct cell_ipa_provider hw;
	struct cell_gsi_cursor tx, rx;
	size_t event_offset[2];
	unsigned next_ring;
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
/* Consume up to budget completions on the workloop. A full budget
 * requests another pass. No channel or event ring identifiers come from
 * userspace. A failed pointer or doorbell retires the entire DMA lease. */
enum cell_ipa_result cell_ipa_poll(struct cell_ipa *ipa, uint64_t generation,
				   unsigned budget, unsigned *consumed);
void cell_ipa_stop(struct cell_ipa *ipa, uint64_t generation);
#ifdef __cplusplus
}
#endif
#endif
