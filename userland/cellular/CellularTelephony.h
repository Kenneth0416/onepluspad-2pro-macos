/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_TELEPHONY_H
#define SM8750_CELLULAR_TELEPHONY_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One local privileged client per explicitly granted MPSS session. No
 * QRTR, SIM, APN, bearer handle or arbitrary modem commands in this ABI. */
#define CELL_PHONE_NAME "org.pjz110.cellular.telephony"
enum { CELL_PHONE_ABI = 1, CELL_PHONE_UNITS = 640, CELL_PHONE_RECEIVE_UNITS = 1530, CELL_PHONE_MAX_CALLS = 16 };
enum cell_phone_operation {
	CELL_PHONE_CONNECT = 1, CELL_PHONE_DISCONNECT, CELL_PHONE_SMS_ON, CELL_PHONE_SMS_OFF,
	CELL_PHONE_SEND, CELL_PHONE_READ, CELL_PHONE_CALLS_ON, CELL_PHONE_CALLS_OFF,
	CELL_PHONE_CALL_LIST, CELL_PHONE_DIAL, CELL_PHONE_ANSWER, CELL_PHONE_END,
	CELL_PHONE_AUDIO_ON, CELL_PHONE_AUDIO_OFF
};
enum cell_phone_event_type {
	CELL_PHONE_DISPATCH = 1, CELL_PHONE_COMPLETION, CELL_PHONE_LINK, CELL_PHONE_MESSAGE,
	CELL_PHONE_STORED, CELL_PHONE_DELIVERY, CELL_PHONE_CALLS, CELL_PHONE_AUDIO, CELL_PHONE_OFFLINE
};

/* Zero all unused fields. id must increase within this connection. token
 * is the latest call revision or a one-shot incoming storage notice. */
struct cell_phone_request {
	uint64_t id, token;
	uint32_t version;
	uint16_t operation, units;
	uint8_t digits, call_id, confirmed, delivery;
	char number[16]; /* counted E.164 including '+' */
	uint16_t text[CELL_PHONE_UNITS];
};
struct cell_phone_call {
	uint8_t id, state, type, direction, mode;
};
struct cell_phone_event {
	uint64_t id, token;
	uint32_t version, kind, error, result, source, state;
	uint16_t message, transaction, units;
	uint8_t count, sequence, family, circuit, ims, access;
	/* Only decoded SMS carries a counted 3GPP originating address. */
	uint8_t origin[12];
	struct cell_phone_call calls[CELL_PHONE_MAX_CALLS];
	uint16_t text[CELL_PHONE_RECEIVE_UNITS];
};

#ifndef __cplusplus
_Static_assert(sizeof(struct cell_phone_request) == 1328, "local request ABI");
_Static_assert(sizeof(struct cell_phone_event) == 3208, "local event ABI");
#endif

#ifdef KERNEL
struct cell_controller;
struct cell_runtime_config;
struct cell_phone_policy {
	void *owner;
	/* Admit the local socket in the connect caller's security context.
	 * Check the grant again on the workloop for each exact operation and
	 * immediately before queued transmissions or delivery of private data.
	 * A user-supplied confirmed bit alone never grants permission. */
	int (*admit)(void *owner);
	int (*active)(void *owner, uint64_t generation);
	int (*allow)(void *owner, const struct cell_phone_request *request);
	uint64_t (*seconds)(void *owner); /* monotonic seconds */
	uint64_t (*utc)(void *owner); /* Unix seconds for optional delivery reports */
	/* Optional, only for a confirmed duplex handset graph. The platform
	 * must enforce microphone authorization, return zero only after both
	 * directions are ready and quiesce both before close_audio returns.
	 * path is enum cell_voice_path. Never substitute a media player graph. */
	int (*open_audio)(void *owner, uint64_t generation, uint8_t id, unsigned path);
	void (*close_audio)(void *owner, uint64_t generation, uint8_t id);
};
/* Opt in after controller_start and before opening this generation. Keep
 * the controller and policy owner alive until unregister succeeds. */
int cell_telephony_register(struct cell_controller *c, struct cell_runtime_config *config,
			    const struct cell_phone_policy *policy);
int cell_telephony_unregister(struct cell_controller *c);
void cell_telephony_check(struct cell_controller *c, uint64_t now);
int cell_telephony_reconnect(const struct cell_controller *c);
void cell_telephony_sleep(struct cell_controller *c, int sleeping);
void cell_telephony_poll(struct cell_controller *c, uint64_t now);
void cell_telephony_offline(struct cell_controller *c);
#else
/* Returns a descriptor or -1 with errno. submit returns zero on queueing
 * only. A DISPATCH event reports dispatch (error is a Darwin errno).
 * COMPLETION is the QMI result. Only DELIVERY reports recipient status.
 * Never reissue a message or call automatically after socket loss. */
int cell_phone_open(void);
int cell_phone_submit(int fd, const struct cell_phone_request *request);
int cell_phone_receive(int fd, struct cell_phone_event *event);
#endif
#ifdef __cplusplus
}
#endif
#endif
