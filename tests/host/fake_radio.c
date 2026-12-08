#include "fake_radio.h"
#include <string.h>
#include <stdlib.h>
int fake_radio_error;
unsigned fake_scan_starts, fake_capture_starts, fake_capture_stops, fake_scan_cancels;
bool fake_scan_ready, fake_passive;
uint64_t fake_now = 1000000;
uint64_t fake_tx_delay;
static radio_receiver_t receiver;
static bool locked;
bool fake_deauth_supported;
unsigned fake_tx_calls;
int fake_tx_error;
uint8_t fake_tx_frame[26], fake_tx_channel;
bool radio_deauth_supported(void) { return fake_deauth_supported; }
int radio_deauth_send(const uint8_t *frame, size_t length, uint8_t channel) {
    if (locked || length != sizeof(fake_tx_frame)) abort();
    ++fake_tx_calls;
    memcpy(fake_tx_frame, frame, length); fake_tx_channel = channel;
    fake_now += fake_tx_delay;
    return fake_tx_error;
}

static radio_ap_t configured_aps[WIFI_AP_MAX];
static unsigned configured_count, configured_total;
static bool configured;
static radio_scan_progress_t progress;
void fake_scan_progress(unsigned completed, unsigned total, unsigned channel) {
    progress = (radio_scan_progress_t){(uint8_t)completed, (uint8_t)total, (uint8_t)channel, fake_passive};
}
bool radio_scan_progress(radio_scan_progress_t *out) { *out = progress; return progress.total != 0; }
void fake_scan_results(const radio_ap_t *aps, unsigned count, unsigned total) {
    if (count > WIFI_AP_MAX || total < count) abort();
    if (count) memcpy(configured_aps, aps, count * sizeof(*aps));
    configured_count = count;
    configured_total = total;
    configured = true;
}

int radio_scan_start(bool passive) {
    ++fake_scan_starts; fake_passive = passive; fake_scan_ready = false;
    fake_scan_progress(0, 11, 1);
    return fake_radio_error;
}
int radio_scan_result(radio_ap_t *aps, unsigned *count, unsigned *total, int *error) {
    if (!fake_scan_ready) return 0;
    if (configured) {
        if (configured_count) memcpy(aps, configured_aps, configured_count * sizeof(*aps));
        *count = configured_count; *total = configured_total; *error = fake_radio_error;
        return 1;
    }
    memset(aps, 0, sizeof(*aps));
    const uint8_t mac[] = {2, 0, 0, 0, 0, 1};
    memcpy(aps[0].bssid, mac, 6);
    memcpy(aps[0].ssid, "lab\033", 4); aps[0].ssid_length = 4;
    aps[0].channel = 6; aps[0].rssi = -42; aps[0].auth = 3;
    *count = 1; *total = 1; *error = fake_radio_error;
    return 1;
}
void fake_scan_complete(void) {
    fake_scan_ready = true;
    if (!fake_radio_error) fake_scan_progress(11, 11, 11);
}
void radio_scan_cancel(void) { ++fake_scan_cancels; fake_scan_ready = true; }
int radio_capture_start(uint8_t channel, radio_receiver_t callback) {
    if (channel < 1 || channel > 14) abort();
    ++fake_capture_starts;
    receiver = fake_radio_error ? NULL : callback;
    return fake_radio_error;
}
void radio_capture_stop(void) { ++fake_capture_stops; receiver = NULL; }
uint64_t radio_now_us(void) { return fake_now; }
void radio_lock(void) { if (locked) abort(); locked = true; }
void radio_unlock(void) { if (!locked) abort(); locked = false; }
void fake_receive(const uint8_t *frame, size_t size, uint8_t channel, int8_t rssi) {
    radio_lock();
    if (receiver) receiver(frame, size, channel, rssi, fake_now);
    radio_unlock();
}
