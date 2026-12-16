#pragma once

#include <stdint.h>

#define WIFI_DEBUG_IFNAME "wdbg0"
#define WIFI_DEBUG_VERSION 6
#define WIFI_DEBUG_IOCTL_INDEX 240
#define WIFI_DEBUG_DATA_MAX 1514

enum {
    WIFI_DEBUG_STATUS,
    WIFI_DEBUG_CONNECT,
    WIFI_DEBUG_DISCONNECT,
    WIFI_DEBUG_RX_EAPOL,
    WIFI_DEBUG_TX_EAPOL,
    WIFI_DEBUG_SET_CCMP,
    WIFI_DEBUG_AUTHORIZE,
    WIFI_DEBUG_RX_SAE,
    WIFI_DEBUG_TX_SAE,
    WIFI_DEBUG_FINISH_SAE,
};

enum {
    WIFI_DEBUG_IDLE,
    WIFI_DEBUG_JOINING,
    WIFI_DEBUG_ASSOCIATED,
    WIFI_DEBUG_CONNECTED,
    WIFI_DEBUG_FAILED,
    WIFI_DEBUG_TRANSPORT_FAILED,
    WIFI_DEBUG_ROAMING,
};

struct wifi_debug_request {
    char ifname[16];
    uint32_t version;
    uint32_t operation;
    uint32_t state;
    uint32_t token;
    uint32_t data_bytes;
    uint16_t wire_rsn_bytes;
    int16_t scan_rssi_dbm;
    int16_t link_rssi_dbm;
    uint16_t chanspec;
    uint8_t mac[6];
    uint8_t bssid[6]; /* CONNECT filter (zero = any); STATUS selected BSSID. */
    uint8_t ssid_bytes;
    uint8_t key_index;
    uint8_t pairwise;
    uint8_t has_rsc;
    uint8_t sae;
    uint8_t sae_h2e;
    uint8_t auth_event;
    uint8_t ap_rsnxe_bytes;
    uint8_t wire_rsnxe_bytes;
    uint8_t reserved[3];
    uint8_t rsc[6];
    uint8_t ssid[32];
    uint8_t data[WIFI_DEBUG_DATA_MAX];
    uint32_t association_generation; /* STATUS snapshot; echoed by EAPOL/key/authorize requests. */
};
