#ifdef FZWIFI_DEAUTH_TX
#include "radio_tx_gate.h"
#include "deauth.h"
#include "wifi_radio.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const uint8_t *granted_frame;
static TaskHandle_t granted_task;

// Alias into the unmodified implementation in the hash-pinned driver object.
extern int fzwifi_original_raw_frame_sanity_check(wifi_interface_t, const void *, int, bool);

void radio_tx_gate_open(const uint8_t *frame) {
    radio_lock();
    granted_frame = frame; granted_task = xTaskGetCurrentTaskHandle();
    radio_unlock();
}
void radio_tx_gate_close(void) {
    radio_lock(); granted_frame = NULL; granted_task = NULL; radio_unlock();
}
int ieee80211_raw_frame_sanity_check(wifi_interface_t interface, const void *buffer, int length, bool sys_seq) {
    radio_lock();
    bool permitted = granted_frame && buffer == granted_frame && granted_task == xTaskGetCurrentTaskHandle() &&
                     interface == WIFI_IF_STA && sys_seq && length == DEAUTH_FRAME_SIZE &&
                     deauth_frame_valid(buffer, (size_t)length);
    if (permitted) { granted_frame = NULL; granted_task = NULL; } // Consume once.
    radio_unlock();
    if (permitted) return 0;
    return fzwifi_original_raw_frame_sanity_check(interface, buffer, length, sys_seq);
}
#else
typedef int radio_tx_gate_disabled_translation_unit;
#endif
