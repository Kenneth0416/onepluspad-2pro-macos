/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_VOICE_H
#define SM8750_CELLULAR_VOICE_H

#include "Cellular.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
	CELL_VOICE_REGISTER = 3, CELL_VOICE_DIAL = 0x20, CELL_VOICE_END = 0x21,
	CELL_VOICE_ANSWER = 0x22, CELL_VOICE_STATUS = 0x2e, CELL_VOICE_REFRESH = 0x2f
};
enum cell_voice_result {
	CELL_VOICE_IGNORED, CELL_VOICE_ACCEPTED, CELL_VOICE_REFUSED, CELL_VOICE_INVALID,
	CELL_VOICE_EXPIRED, CELL_VOICE_SUPERSEDED
};
enum cell_voice_direction { CELL_VOICE_MO = 1, CELL_VOICE_MT = 2 };

struct cell_voice_capability {
	enum cell_availability voice; /* IMS voice capability and registration are independent. */
	enum cell_ims_reg registration;
	uint8_t registered, circuit, ims;
};

struct cell_voice_request {
	uint16_t transaction, message;
	size_t length;
	uint8_t body[19]; /* TLVs only. Clear after handoff. */
};

struct cell_voice_call {
	uint8_t id, state, type, direction, mode; /* cell_call_*, cell_voice_direction */
};

/* Serialize one zero-initialized instance per subscription. Reset on endpoint,
 * grant or subscription change. No remote numbers or contacts are retained.
 * A fresh valid snapshot is required after issuing a call command. */
struct cell_voice {
	uint64_t revision, started;
	uint16_t waiting, message, last_transaction, error;
	uint8_t target, reply_id, valid, blocked, count;
	struct cell_voice_call calls[UINT8_MAX];
};

/* Route an existing ordinary voice call only. NAS NR coverage alone never
 * identifies a VoNR media path, nor does IMS registration identify VoLTE. */
enum cell_voice_path { CELL_MEDIA_NONE, CELL_MEDIA_CIRCUIT, CELL_MEDIA_VOLTE };
enum cell_voice_path cell_voice_path_for_call(const struct cell_voice *v, const struct cell_status *s,
					      uint64_t revision, uint8_t id);
struct cell_voice_capability cell_voice_service(const struct cell_status *status);
int cell_voice_watch(struct cell_voice *v, uint16_t tx, int enable, struct cell_voice_request *out);
int cell_voice_refresh(struct cell_voice *v, uint16_t tx, struct cell_voice_request *out);
int cell_voice_update(struct cell_voice *v, uint16_t message, const uint8_t *body, size_t length);
int cell_voice_dial(struct cell_voice *v, const struct cell_status *status, const char *e164, size_t length,
		    int confirmed, uint16_t tx, struct cell_voice_request *out);
int cell_voice_action(struct cell_voice *v, uint64_t revision, uint8_t id, uint16_t message,
		      int confirmed, uint16_t tx, struct cell_voice_request *out);
/* Success of a command is not a call state. Only STATUS and REFRESH report calls. */
enum cell_voice_result cell_voice_reply(struct cell_voice *v, uint16_t tx, uint16_t message,
					const uint8_t *body, size_t length);
enum cell_voice_result cell_voice_expire(struct cell_voice *v, uint16_t tx);
void cell_voice_reset(struct cell_voice *v);

#ifdef __cplusplus
}
#endif
#endif
