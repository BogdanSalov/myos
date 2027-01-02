#ifndef LIB_NET_WIRELESS_H
#define LIB_NET_WIRELESS_H

#include <types.h>

/*
 * MyOS wireless scan interface.
 *
 * These ioctls are issued on any AF_INET datagram socket. They expose scan
 * control and a snapshot of the MT7921E BSS table without making 802.11
 * management frames look like Ethernet packets to the IPv4 stack.
 */
#define SIOCWIFISCAN          0x89F0U
#define SIOCGWIFISTATUS       0x89F1U
#define SIOCGWIFISCANRESULT   0x89F2U
#define SIOCWIFICONNECT       0x89F3U
#define SIOCGWIFICONNECT      0x89F4U
#define SIOCWIFIDISCONNECT    0x89F5U

#define WIFI_CONNECT_IDLE          0U
#define WIFI_CONNECT_AUTHENTICATING 1U
#define WIFI_CONNECT_ASSOCIATING   2U
#define WIFI_CONNECT_WPA2          3U
#define WIFI_CONNECT_CONNECTED     4U
#define WIFI_CONNECT_FAILED        5U

#define WIFI_SCAN_MAX_SSIDS       4U
#define WIFI_SCAN_MAX_SSID_LEN   32U
#define WIFI_SCAN_MAX_CHANNELS   64U

#define WIFI_SCAN_IDLE       0U
#define WIFI_SCAN_ACTIVE     1U
#define WIFI_SCAN_COMPLETE   2U
#define WIFI_SCAN_FAILED     3U

#define WIFI_SECURITY_WEP      (1U << 0)
#define WIFI_SECURITY_WPA      (1U << 1)
#define WIFI_SECURITY_WPA2     (1U << 2)
#define WIFI_SECURITY_WPA3     (1U << 3)
#define WIFI_SECURITY_UNKNOWN  (1U << 4)

typedef struct {
    uint8_t length; /* Zero-length entry selects wildcard probing. */
    uint8_t data[WIFI_SCAN_MAX_SSID_LEN];
} wifi_scan_ssid_t;

typedef struct {
    uint8_t band;       /* 1 = 2.4 GHz, 2 = 5 GHz */
    uint8_t channel;
} wifi_scan_channel_t;

typedef struct {
    uint8_t passive;
    uint8_t ssid_count;
    uint8_t channel_count;
    uint8_t reserved;
    wifi_scan_ssid_t ssids[WIFI_SCAN_MAX_SSIDS];
    wifi_scan_channel_t channels[WIFI_SCAN_MAX_CHANNELS];
} wifi_scan_request_t;

typedef struct {
    uint32_t state;
    uint32_t sequence;
    uint32_t result_count;
} wifi_scan_status_t;

typedef struct {
    uint32_t index;          /* input: zero-based result index */
    uint32_t result_count;   /* output: current number of BSS entries */
    uint8_t valid;
    uint8_t bssid[6];
    uint8_t ssid_length;
    uint8_t ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t band;            /* 1 = 2.4 GHz, 2 = 5 GHz, 3 = 6 GHz */
    uint8_t channel;
    int8_t rssi_dbm;
    uint8_t security;        /* WIFI_SECURITY_* bitmask */
    uint8_t generation;      /* Wi-Fi 4, 5, 6; 0 for 802.11a/b/g */
    uint8_t width_mhz;       /* of its channel: 20, 40, 80 */
} wifi_scan_result_t;

/* Connect to an open (zero passphrase length), WPA2-Personal or WPA3-Personal
 * BSS from the latest scan; WPA3 is used wherever the access point has it. */
#define WIFI_CONNECT_PASSPHRASE_MAX 63U
typedef struct {
    uint32_t index;
    uint8_t passphrase_length;
    uint8_t passphrase[WIFI_CONNECT_PASSPHRASE_MAX];
} wifi_connect_request_t;

typedef struct {
    uint32_t state;
    int32_t error;
    uint8_t bssid[6];
    uint16_t failed_stage;   /* WIFI_CONNECT_* state at failure, or zero;
                                CONNECTED: an established link was lost */
    /* Of the access point; the link itself from CONNECTED on. */
    uint8_t band, channel;
    uint8_t security;        /* one of WIFI_SECURITY_*, 0: open */
    uint8_t generation, width_mhz;
} wifi_connect_status_t;

#endif
