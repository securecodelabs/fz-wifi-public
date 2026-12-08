#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_CLIENT_MAX 32
// Observed infrastructure data addresses, not an authenticated association list.
typedef struct {
    uint8_t mac[6];
    bool have_rssi;
    int8_t rssi;
    uint32_t tx, rx;
    uint64_t last_us;
} wifi_client_t;
typedef struct {
    bool active;
    uint8_t bssid[6], channel;
    unsigned count;
    uint32_t overflow;
    uint64_t deadline_us;
    const char *reason;
    wifi_client_t rows[WIFI_CLIENT_MAX];
} wifi_clients_t;
// The service serializes these functions using the radio adapter's lock.
void wifi_clients_begin(wifi_clients_t *clients, const uint8_t bssid[6], uint8_t channel,
                        uint64_t now, uint32_t seconds);
void wifi_clients_tick(wifi_clients_t *clients, uint64_t now);
void wifi_clients_finish(wifi_clients_t *clients, const char *reason);
void wifi_clients_ingest(wifi_clients_t *clients, const uint8_t *frame, size_t length,
                         uint8_t channel, int8_t rssi, uint64_t now);
