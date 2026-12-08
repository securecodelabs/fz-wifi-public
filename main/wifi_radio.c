#include "wifi_radio.h"
#include "wifi_scan.h"
#include "deauth.h"
#include "radio_tx_gate.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <string.h>

static bool initialized;
static atomic_bool scan_done = true, scan_cancelled;
static bool scan_passive;
static int scan_error;
static wifi_scan_results_t scan_results;
static uint8_t scan_first, scan_channels;
static atomic_uint scan_progress;
static radio_receiver_t receiver;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
void radio_lock(void) { portENTER_CRITICAL(&lock); }
void radio_unlock(void) { portEXIT_CRITICAL(&lock); }
uint64_t radio_now_us(void) { return (uint64_t)esp_timer_get_time(); }

static int initialize(void) {
    if (initialized) return ESP_OK;
    // Do not automatically erase NVS on errors; report them to the console.
    esp_err_t error = nvs_flash_init();
    if (error != ESP_OK) return error;
    error = esp_event_loop_create_default();
    if (error != ESP_OK && error != ESP_ERR_INVALID_STATE) return error;
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    error = esp_wifi_init(&config);
    if (error != ESP_OK) return error;
    if ((error = esp_wifi_set_storage(WIFI_STORAGE_RAM)) == ESP_OK &&
        (error = esp_wifi_set_mode(WIFI_MODE_STA)) == ESP_OK)
        error = esp_wifi_start();
    if (error != ESP_OK) { (void)esp_wifi_deinit(); return error; }
    initialized = true;
    return ESP_OK;
}

static void set_scan_progress(unsigned completed, unsigned channel) {
    atomic_store(&scan_progress, completed | ((unsigned)scan_channels << 8) |
                                (channel << 16) | ((unsigned)scan_passive << 24));
}
bool radio_scan_progress(radio_scan_progress_t *progress) {
    unsigned value = atomic_load(&scan_progress);
    *progress = (radio_scan_progress_t){(uint8_t)value, (uint8_t)(value >> 8),
                                       (uint8_t)(value >> 16), (value >> 24) != 0};
    return progress->total != 0;
}
static void scan_worker(void *unused) {
    (void)unused;
    wifi_scan_config_t config = {
        .show_hidden = true,
        .scan_type = scan_passive ? WIFI_SCAN_TYPE_PASSIVE : WIFI_SCAN_TYPE_ACTIVE,
    };
    config.scan_time.passive = 300;
    if (!scan_passive) { config.scan_time.active.min = 100; config.scan_time.active.max = 200; }
    for (unsigned channel = scan_first; channel < (unsigned)scan_first + scan_channels; ++channel) {
        if (atomic_load(&scan_cancelled)) break;
        config.channel = (uint8_t)channel;
        set_scan_progress(channel - scan_first, channel);
        scan_error = esp_wifi_scan_start(&config, true);
        uint16_t total = 0;
        if (scan_error == ESP_OK && !atomic_load(&scan_cancelled))
            scan_error = esp_wifi_scan_get_ap_num(&total);
        for (unsigned i = 0; scan_error == ESP_OK && i < total; ++i) {
            if (atomic_load(&scan_cancelled)) break;
            wifi_ap_record_t sdk_ap;
            scan_error = esp_wifi_scan_get_ap_record(&sdk_ap);
            if (scan_error != ESP_OK) break;
            radio_ap_t ap = {0};
            memcpy(ap.bssid, sdk_ap.bssid, 6);
            ap.ssid_length = (uint8_t)strnlen((const char *)sdk_ap.ssid, 32);
            memcpy(ap.ssid, sdk_ap.ssid, ap.ssid_length);
            ap.channel = sdk_ap.primary;
            ap.rssi = sdk_ap.rssi;
            ap.auth = (unsigned)sdk_ap.authmode;
            ap.wps = sdk_ap.wps;
            if (!wifi_scan_results_add(&scan_results, &ap)) scan_error = ESP_ERR_NO_MEM;
        }
        (void)esp_wifi_clear_ap_list();
        if (scan_error != ESP_OK || atomic_load(&scan_cancelled)) break;
        set_scan_progress(channel - scan_first + 1, channel);
    }
    (void)esp_wifi_clear_ap_list(); // Release SDK scan memory on success, cancellation, or error.
    atomic_store(&scan_done, true); // Publish results only after all writes are complete.
    vTaskDelete(NULL);
}
int radio_scan_start(bool passive) {
    int error = initialize();
    if (error) return error;
    if (!atomic_load(&scan_done)) return ESP_ERR_INVALID_STATE;
    wifi_country_t country;
    error = esp_wifi_get_country(&country);
    if (error != ESP_OK) return error;
    if (!country.schan || !country.nchan || (unsigned)country.schan + country.nchan > 15)
        return ESP_ERR_INVALID_ARG;
    scan_passive = passive;
    scan_first = country.schan;
    scan_channels = country.nchan;
    wifi_scan_results_init(&scan_results);
    set_scan_progress(0, scan_first);
    scan_error = ESP_OK;
    atomic_store(&scan_cancelled, false);
    atomic_store(&scan_done, false);
    if (xTaskCreate(scan_worker, "wifi_scan", 4096, NULL, 2, NULL) != pdPASS) {
        atomic_store(&scan_done, true);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
int radio_scan_result(radio_ap_t *aps, unsigned *count, unsigned *total, int *error) {
    if (!atomic_load(&scan_done)) return 0;
    *count = scan_results.count;
    *total = scan_results.total;
    *error = scan_error;
    memcpy(aps, scan_results.aps, scan_results.count * sizeof(*aps));
    return 1;
}
void radio_scan_cancel(void) {
    atomic_store(&scan_cancelled, true);
    (void)esp_wifi_scan_stop();
}
static void receive(void *buffer, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT && type != WIFI_PKT_DATA) return;
    const wifi_promiscuous_pkt_t *packet = buffer;
    if (packet->rx_ctrl.rx_state || packet->rx_ctrl.sig_len < 4) return;
    uint64_t now = radio_now_us();
    radio_lock();
    if (receiver) receiver(packet->payload, packet->rx_ctrl.sig_len - 4,
                           packet->rx_ctrl.channel, packet->rx_ctrl.rssi, now);
    radio_unlock();
}
int radio_capture_start(uint8_t channel, radio_receiver_t callback) {
    int error = initialize();
    if (error) return error;
    error = esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    if (error) return error;
    wifi_promiscuous_filter_t filter = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA};
    error = esp_wifi_set_promiscuous_filter(&filter);
    if (!error) error = esp_wifi_set_promiscuous_rx_cb(receive);
    if (error) return error;
    radio_lock();
    receiver = callback;
    radio_unlock();
    error = esp_wifi_set_promiscuous(true);
    if (error) radio_capture_stop();
    return error;
}
void radio_capture_stop(void) {
    radio_lock();
    receiver = NULL; // In-flight callbacks finish before this returns.
    radio_unlock();
    if (initialized) (void)esp_wifi_set_promiscuous(false);
}
bool radio_deauth_supported(void) {
#ifdef FZWIFI_DEAUTH_TX
    return true;
#else
    return false;
#endif
}
int radio_deauth_send(const uint8_t *frame, size_t length, uint8_t channel) {
#ifdef FZWIFI_DEAUTH_TX
    if (!initialized || !deauth_frame_valid(frame, length)) return ESP_ERR_INVALID_ARG;
    radio_lock(); bool capturing = receiver != NULL; radio_unlock();
    if (!capturing || !atomic_load(&scan_done)) return ESP_ERR_INVALID_STATE;
    uint8_t current;
    wifi_second_chan_t secondary;
    int error = esp_wifi_get_channel(&current, &secondary);
    if (error) return error;
    if (current != channel || channel < 1 || channel > 14) return ESP_ERR_INVALID_STATE;
    // No channel changes or arbitrary raw frame API escape hatch.
    radio_tx_gate_open(frame);
    error = esp_wifi_80211_tx(WIFI_IF_STA, frame, (int)length, true);
    radio_tx_gate_close();
    return error;
#else
    (void)frame; (void)length; (void)channel;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
