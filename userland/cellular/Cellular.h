/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_H
#define SM8750_CELLULAR_H

#include "QcomQrtr.h"
#include "CellularMap.h"

#ifdef __cplusplus
extern "C" {
#endif

enum cell_source { CELL_UIM, CELL_NAS, CELL_WDS, CELL_WMS, CELL_IMSA, CELL_SOURCES };
enum cell_result {
	CELL_OFFLINE, CELL_PENDING, CELL_VALID, CELL_REFUSED, CELL_MALFORMED,
	CELL_QUEUE_FULL, CELL_EXPIRED, CELL_STALE
};
enum cell_sim { SIM_UNKNOWN, SIM_ABSENT, SIM_NOT_READY, SIM_READY, SIM_ERROR };

/* libqmi qmi-enums-nas.h:63–73,594–614, qmi-enums-wds.h:1136–1140. */
enum cell_registration { REG_NONE, REG_REGISTERED, REG_SEARCHING, REG_DENIED, REG_UNKNOWN };
enum cell_attach { PS_UNKNOWN, PS_ATTACHED, PS_DETACHED };
enum cell_packet { PDN_UNKNOWN, PDN_DOWN, PDN_UP, PDN_SUSPENDED, PDN_STARTING };
enum cell_radio {
	RAT_GSM = 1u << 4, RAT_UMTS = 1u << 5, RAT_LTE = 1u << 8,
	RAT_TDSCDMA = 1u << 9, RAT_NR = 1u << 12
};

struct cell_serving {
	enum cell_registration registration;
	enum cell_attach packet;
	uint32_t radios;
	uint16_t mcc, mnc;
	uint8_t has_plmn, mnc_digits; /* 0 digits means the width was not reported. */
	uint8_t name_length;
	uint8_t name[UINT8_MAX]; /* NAS Current PLMN, counted network description. */
};

/* qmi-enums-wms.h:499–503, qmi-enums-imsa.h:68–86. Zero is unspecified. */
enum cell_sms_transport {
	SMS_UNKNOWN, SMS_NO_SERVICE, SMS_ACQUIRING, SMS_FAILED, SMS_LIMITED, SMS_FULL
};
enum cell_availability { IMS_UNKNOWN, IMS_UNAVAILABLE, IMS_LIMITED, IMS_AVAILABLE };
enum cell_access { ACCESS_UNKNOWN, ACCESS_WLAN, ACCESS_WWAN, ACCESS_IWLAN };

struct cell_ims {
	enum cell_availability sms, voice;
	enum cell_access sms_access, voice_access;
};

struct cell_status {
	enum cell_result source[CELL_SOURCES];
	enum cell_sim sim;
	struct cell_serving serving;
	enum cell_packet bearer;
	uint8_t reconfigure;
	enum cell_sms_transport sms_transport;
	struct cell_ims ims;
};

/* One single-threaded MPSS QRTR link. Instances are the exact announcements
 * for this subscription (version | instance << 8), never a wildcard. */
struct cell_link {
	QcomQrtr router;
	struct cell_status status;
	uint32_t first_port, instances[CELL_SOURCES], remote[CELL_SOURCES];
	uint16_t serial, waiting[CELL_SOURCES];
	struct cell_map_route map;
};

int cell_start(struct cell_link *link, QcomQrtrSend queue, void *context,
	       uint32_t node, uint32_t first_port, const uint32_t instances[CELL_SOURCES]);
int cell_receive(struct cell_link *link, const uint8_t *frame, uint32_t length);
/* Drain an outstanding QRTR flow-control acknowledgement on a writable event. */
int cell_flush(struct cell_link *link);
int cell_refresh(struct cell_link *link, enum cell_source source);
void cell_expire(struct cell_link *link, enum cell_source source, uint16_t transaction);
void cell_stop(struct cell_link *link);

struct cell_network {
	uint8_t enabled, ipv4, ipv6;
};
enum cell_data {
	CELL_DATA_UNKNOWN, CELL_NO_SIM, CELL_SIM_UNREADY, CELL_NO_REGISTRATION, CELL_NOT_ATTACHED,
	CELL_NO_BEARER, CELL_RECONFIGURE, CELL_NO_SERVICE, CELL_NO_IP, CELL_CONFIGURED,
	CELL_BEARER_READY
};
enum cell_data cell_bearer_state(const struct cell_status *status);
enum cell_data cell_data_state(const struct cell_status *status, const struct cell_network *network);

#ifdef __cplusplus
}
#endif

#endif
