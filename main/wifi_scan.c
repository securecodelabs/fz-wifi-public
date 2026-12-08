#include "wifi_scan.h"
#include <string.h>

void wifi_scan_results_init(wifi_scan_results_t *r) { memset(r, 0, sizeof(*r)); }
static bool before(const radio_ap_t *a, const radio_ap_t *b) {
    return a->rssi > b->rssi || (a->rssi == b->rssi && memcmp(a->bssid, b->bssid, 6) < 0);
}
bool wifi_scan_results_add(wifi_scan_results_t *r, const radio_ap_t *ap) {
    bool known = false;
    for (unsigned i = 0; i < r->total; ++i)
        if (!memcmp(r->seen[i], ap->bssid, 6)) { known = true; break; }
    if (!known) {
        if (r->total == WIFI_SCAN_SEEN_MAX) return false;
        memcpy(r->seen[r->total++], ap->bssid, 6);
    }
    radio_ap_t candidate = *ap;
    for (unsigned i = 0; i < r->count; ++i) {
        if (memcmp(r->aps[i].bssid, ap->bssid, 6)) continue;
        if (r->aps[i].rssi >= ap->rssi) {
            if (!r->aps[i].ssid_length && ap->ssid_length) {
                memcpy(r->aps[i].ssid, ap->ssid, sizeof(ap->ssid));
                r->aps[i].ssid_length = ap->ssid_length;
            }
            return true;
        }
        if (!candidate.ssid_length) {
            memcpy(candidate.ssid, r->aps[i].ssid, sizeof(candidate.ssid));
            candidate.ssid_length = r->aps[i].ssid_length;
        }
        memmove(&r->aps[i], &r->aps[i + 1], (r->count - i - 1) * sizeof(r->aps[0]));
        --r->count;
        break;
    }
    unsigned at = 0;
    while (at < r->count && !before(&candidate, &r->aps[at])) ++at;
    if (at == WIFI_AP_MAX) return true;
    if (r->count < WIFI_AP_MAX) ++r->count;
    memmove(&r->aps[at + 1], &r->aps[at], (r->count - at - 1) * sizeof(r->aps[0]));
    r->aps[at] = candidate;
    return true;
}
