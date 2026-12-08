#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_NOT_SUPPORTED 0x106
typedef struct { int unused; } wifi_init_config_t;
#define WIFI_INIT_CONFIG_DEFAULT() ((wifi_init_config_t){0})
enum { WIFI_STORAGE_RAM, WIFI_MODE_STA, WIFI_SCAN_TYPE_PASSIVE, WIFI_SCAN_TYPE_ACTIVE,
       WIFI_SECOND_CHAN_NONE, WIFI_PKT_MGMT, WIFI_PKT_DATA };
#define WIFI_PROMIS_FILTER_MASK_MGMT 1
#define WIFI_PROMIS_FILTER_MASK_DATA 2
typedef struct { uint8_t schan, nchan; } wifi_country_t;
typedef struct {
    bool show_hidden;
    int scan_type;
    uint8_t channel;
    union { unsigned passive; struct { unsigned min, max; } active; } scan_time;
} wifi_scan_config_t;
typedef struct {
    uint8_t bssid[6], ssid[33], primary;
    int8_t rssi;
    unsigned authmode;
    bool wps;
} wifi_ap_record_t;
typedef int wifi_promiscuous_pkt_type_t;
typedef struct {
    struct { unsigned rx_state, sig_len; uint8_t channel; int8_t rssi; } rx_ctrl;
    uint8_t payload[1];
} wifi_promiscuous_pkt_t;
typedef struct { unsigned filter_mask; } wifi_promiscuous_filter_t;
esp_err_t esp_wifi_init(const wifi_init_config_t*);
esp_err_t esp_wifi_set_storage(int);
esp_err_t esp_wifi_set_mode(int);
esp_err_t esp_wifi_start(void);
esp_err_t esp_wifi_deinit(void);
esp_err_t esp_wifi_get_country(wifi_country_t*);
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t*, bool);
esp_err_t esp_wifi_scan_stop(void);
esp_err_t esp_wifi_scan_get_ap_num(uint16_t*);
esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t*);
esp_err_t esp_wifi_clear_ap_list(void);
esp_err_t esp_wifi_set_channel(uint8_t, int);
esp_err_t esp_wifi_set_promiscuous_filter(const wifi_promiscuous_filter_t*);
esp_err_t esp_wifi_set_promiscuous_rx_cb(void (*)(void*, wifi_promiscuous_pkt_type_t));
esp_err_t esp_wifi_set_promiscuous(bool);
