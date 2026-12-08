#pragma once
#include "wifi_radio.h"

/* Keep the strongest 32 APs, with a bounded identity set for exact deduplication.
 * Exceeding the identity budget fails the scan instead of publishing wrong totals. */
#define WIFI_SCAN_SEEN_MAX 1024
typedef struct {
    radio_ap_t aps[WIFI_AP_MAX];
    uint8_t seen[WIFI_SCAN_SEEN_MAX][6];
    unsigned count, total;
} wifi_scan_results_t;
void wifi_scan_results_init(wifi_scan_results_t *results);
bool wifi_scan_results_add(wifi_scan_results_t *results, const radio_ap_t *ap);
