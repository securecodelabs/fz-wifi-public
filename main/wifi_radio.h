#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define WIFI_AP_MAX 32
// Stable application data; ESP-IDF types remain inside the hardware adapter.
typedef struct {
    uint8_t bssid[6], ssid[32], ssid_length, channel;
    int8_t rssi;
    unsigned auth;
    bool wps;
} radio_ap_t;
typedef void (*radio_receiver_t)(const uint8_t *, size_t, uint8_t, int8_t, uint64_t);
int radio_scan_start(bool passive);
typedef struct {
    uint8_t completed, total, channel;
    bool passive;
} radio_scan_progress_t;
// Consistent snapshot of actual completed channel scans, including the final result.
bool radio_scan_progress(radio_scan_progress_t *progress);
// 0=working, 1=finished; copies a bounded result snapshot and SDK result code.
int radio_scan_result(radio_ap_t *aps, unsigned *count, unsigned *total, int *error);
void radio_scan_cancel(void);
int radio_capture_start(uint8_t channel, radio_receiver_t receiver);
void radio_capture_stop(void);
bool radio_deauth_supported(void);
int radio_deauth_send(const uint8_t *frame, size_t length, uint8_t channel);
uint64_t radio_now_us(void);
void radio_lock(void);
void radio_unlock(void);
