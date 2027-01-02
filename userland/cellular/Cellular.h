/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_CELLULAR_H
#define SM8750_CELLULAR_H

#include "QcomQrtr.h"
#include "CellularMap.h"
#include "CellularWDS.h"
#include "CellularMux.h"

#ifdef __cplusplus
extern "C" {
#endif

/* CELL_SOURCES stays the size of the original instance array. VOICE
 * adds one port. IMS registration shares the IMSA service client. */
enum cell_source {
	CELL_UIM, CELL_NAS, CELL_WDS, CELL_WMS, CELL_IMSA, CELL_SOURCES,
	CELL_VOICE = CELL_SOURCES, CELL_IMS_REG, CELL_WDS_SETTINGS, CELL_STATUS_COUNT
};
enum { CELL_VOICE_PORTS = CELL_SOURCES + 1, CELL_WDS_FILTER_BYTES = 7 };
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
	enum cell_attach packet, circuit;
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

/* libqmi qmi-enums-imsa.h:50-55 and qmi-enums-voice.h:62-133. */
enum cell_ims_reg { IMS_REG_UNKNOWN, IMS_REG_NONE, IMS_REGISTERING, IMS_REGISTERED, IMS_REG_LIMITED };
struct cell_ims_registration {
	enum cell_ims_reg state;
	enum cell_access access;
};

enum cell_call_state {
	CALL_UNKNOWN, CALL_ORIGINATING, CALL_INCOMING, CALL_ACTIVE, CALL_CONTROL,
	CALL_ALERTING, CALL_HELD, CALL_WAITING, CALL_DISCONNECTING, CALL_ENDED,
	CALL_SETUP, CALL_PREALERTING, CALL_STATES
};
enum cell_call_type { CALL_VOICE, CALL_VOICE_IP, CALL_TYPES };
enum cell_call_mode { CALL_MODE_UNKNOWN, CALL_CDMA, CALL_GSM, CALL_UMTS, CALL_LTE, CALL_MODES };

struct cell_calls {
	uint8_t current; /* ordinary calls excluding CALL_ENDED */
	uint8_t count[CALL_STATES][CALL_TYPES][CALL_MODES];
};

struct cell_status {
	enum cell_result source[CELL_STATUS_COUNT];
	enum cell_sim sim;
	struct cell_serving serving;
	enum cell_packet bearer;
	uint8_t reconfigure;
	enum cell_sms_transport sms_transport;
	struct cell_ims ims;
	struct cell_ims_registration ims_registration;
	struct cell_calls calls;
	uint8_t data_families; /* enabled MAP families, no addresses */
};

/* Network-order bytes, IPv4 in the first four octets. A set DNS bit
 * indicates that the corresponding slot has a nonzero address. */
struct cell_ip_settings {
	uint64_t generation;
	enum cell_map_family family;
	uint32_t mtu;
	uint8_t prefix, has_gateway, gateway_prefix, dns_mask;
	uint8_t address[16], gateway[16], dns[2][16];
};

/* One single-threaded MPSS QRTR link. Instances are the exact announcements
 * for this subscription (version | instance << 8), never a wildcard. */
struct cell_link {
	QcomQrtr router;
	struct cell_status status;
	uint32_t first_port, instances[CELL_VOICE_PORTS], remote[CELL_STATUS_COUNT];
	uint16_t serial, waiting[CELL_STATUS_COUNT];
	uint8_t ports;
	struct cell_map_route map;
	struct cell_ip_settings settings;
	struct cell_map_sink *sink;
	struct cell_control *control;
	struct cell_wda *wda;
	struct cell_wds_session session;
	struct cell_mux mux;
};

int cell_start(struct cell_link *link, QcomQrtrSend queue, void *context,
	       uint32_t node, uint32_t first_port, const uint32_t instances[CELL_SOURCES]);
/* Optional, immediately after cell_start and before receiving any frames.
 * The owner reserves first_port + CELL_VOICE and supplies VOICE indications. */
int cell_watch_voice(struct cell_link *link, uint32_t instance);
/* Optional: reserve the provider's new generation before MAP binding.
 * Only on an already-up WDS client. The snapshot expires on link changes. */
int cell_wds_request(struct cell_link *link, uint64_t generation);
const struct cell_ip_settings *cell_wds_current(const struct cell_link *link, uint64_t generation);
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
