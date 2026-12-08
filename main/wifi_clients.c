#include "wifi_clients.h"
#include <string.h>

static bool unicast(const uint8_t mac[6]) {
    unsigned nonzero = 0;
    for (unsigned i = 0; i < 6; ++i) nonzero |= mac[i];
    return nonzero && !(mac[0] & 1);
}
static void increment(uint32_t *value) { if (*value != UINT32_MAX) ++*value; }
void wifi_clients_begin(wifi_clients_t *c, const uint8_t bssid[6], uint8_t channel,
                        uint64_t now, uint32_t seconds) {
    memset(c, 0, sizeof(*c));
    memcpy(c->bssid, bssid, 6);
    c->channel = channel;
    c->deadline_us = now + (uint64_t)seconds * 1000000;
    c->active = true;
    c->reason = "running";
}
void wifi_clients_finish(wifi_clients_t *c, const char *reason) {
    c->active = false;
    c->reason = reason;
}
void wifi_clients_tick(wifi_clients_t *c, uint64_t now) {
    if (c->active && now >= c->deadline_us) wifi_clients_finish(c, "timeout");
}
void wifi_clients_ingest(wifi_clients_t *c, const uint8_t *p, size_t n,
                         uint8_t channel, int8_t rssi, uint64_t now) {
    wifi_clients_tick(c, now);
    if (!c->active || channel != c->channel || !p || n < 24) return;
    // Only ordinary data/null and QoS data/null headers. Payload can be encrypted;
    // no payload inspection, storage, decryption or management-frame inference.
    if (p[0] != 0x08 && p[0] != 0x48 && p[0] != 0x88 && p[0] != 0xc8) return;
    size_t header = 24;
    if (p[0] & 0x80) header += 2 + ((p[1] & 0x80) ? 4u : 0u);
    if (n < header) return;
    unsigned direction = p[1] & 3;
    if (direction != 1 && direction != 2) return; // Exclude IBSS and four-address WDS.
    bool from_client = direction == 1;
    if (memcmp(p + (from_client ? 4 : 10), c->bssid, 6)) return;
    const uint8_t *mac = p + (from_client ? 10 : 4);
    if (!unicast(mac) || !memcmp(mac, c->bssid, 6)) return;
    unsigned i;
    for (i = 0; i < c->count; ++i) if (!memcmp(mac, c->rows[i].mac, 6)) break;
    if (i == c->count) {
        if (i == WIFI_CLIENT_MAX) { increment(&c->overflow); return; }
        memcpy(c->rows[i].mac, mac, 6);
        ++c->count;
    }
    wifi_client_t *row = &c->rows[i];
    if (now > row->last_us) row->last_us = now;
    if (from_client) {
        increment(&row->tx);
        row->rssi = rssi;
        row->have_rssi = true;
    } else increment(&row->rx); // Downlink RSSI belongs to the AP, not this client.
}
