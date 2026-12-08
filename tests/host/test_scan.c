/* Actual scan adapter and result merger; replace only the ESP-IDF/FreeRTOS boundary. */
#include "wifi_scan.h"
#include "esp_wifi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static void (*worker)(void*);
static wifi_country_t country = {1, 11};
static unsigned channel, calls, stops, clears, available, fetched, fail_channel, cancel_channel;
static bool expected_passive, task_fail, empty_scan, cancel_record;
static int country_error, scan_error, count_error, record_error;
esp_err_t nvs_flash_init(void) { return 0; }
esp_err_t esp_event_loop_create_default(void) { return 0; }
int64_t esp_timer_get_time(void) { return 0; }
esp_err_t esp_wifi_init(const wifi_init_config_t* c) { (void)c; return 0; }
esp_err_t esp_wifi_set_storage(int s) { (void)s; return 0; }
esp_err_t esp_wifi_set_mode(int m) { (void)m; return 0; }
esp_err_t esp_wifi_start(void) { return 0; }
esp_err_t esp_wifi_deinit(void) { return 0; }
esp_err_t esp_wifi_get_country(wifi_country_t* c) { *c = country; return country_error; }
esp_err_t esp_wifi_set_channel(uint8_t c, int s) { (void)c; (void)s; return 0; }
esp_err_t esp_wifi_set_promiscuous_filter(const wifi_promiscuous_filter_t* f) { (void)f; return 0; }
esp_err_t esp_wifi_set_promiscuous_rx_cb(void (*cb)(void*, wifi_promiscuous_pkt_type_t)) { (void)cb; return 0; }
esp_err_t esp_wifi_set_promiscuous(bool enabled) { (void)enabled; return 0; }
int xTaskCreate(void (*fn)(void*), const char* name, unsigned stack, void* arg, unsigned priority, void* handle) {
    (void)name; (void)stack; (void)arg; (void)priority; (void)handle;
    CHECK(!worker);
    if (task_fail) return 0;
    worker = fn;
    return 1;
}
void vTaskDelete(void* task) { CHECK(!task); }
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t* c, bool block) {
    CHECK(block && c->show_hidden && c->channel == country.schan + calls);
    CHECK(c->scan_type == (expected_passive ? WIFI_SCAN_TYPE_PASSIVE : WIFI_SCAN_TYPE_ACTIVE));
    if (expected_passive) CHECK(c->scan_time.passive == 300);
    else CHECK(c->scan_time.active.min == 100 && c->scan_time.active.max == 200);
    channel = c->channel;
    radio_scan_progress_t p;
    CHECK(radio_scan_progress(&p));
    CHECK(p.completed == calls && p.total == country.nchan && p.channel == channel);
    CHECK(p.passive == expected_passive);
    CHECK(!available); /* Previous driver list must have been freed before changing channels. */
    ++calls;
    available = empty_scan ? 0 : 2;
    fetched = 0;
    if (channel == cancel_channel) radio_scan_cancel();
    return channel == fail_channel ? scan_error : 0;
}
esp_err_t esp_wifi_scan_stop(void) { ++stops; return 0; }
esp_err_t esp_wifi_scan_get_ap_num(uint16_t* count) { *count = (uint16_t)available; return count_error; }
esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t* ap) {
    CHECK(available);
    if (record_error) return record_error;
    --available;
    memset(ap, 0, sizeof(*ap));
    ap->bssid[0] = 2;
    ap->bssid[5] = fetched++ ? 99 : (uint8_t)channel; /* One BSSID overlaps all channels. */
    memcpy(ap->ssid, "Lab", 3);
    ap->primary = (uint8_t)channel;
    ap->rssi = (int8_t)(-80 + channel);
    ap->authmode = 3;
    if (cancel_record) radio_scan_cancel();
    return 0;
}
esp_err_t esp_wifi_clear_ap_list(void) { ++clears; available = 0; return 0; }
static void run_worker(void) { CHECK(worker); void (*fn)(void*) = worker; worker = NULL; fn(NULL); }
static void reset(void) {
    CHECK(!worker && !available);
    country = (wifi_country_t){1, 11};
    calls = stops = clears = fail_channel = cancel_channel = 0;
    task_fail = empty_scan = cancel_record = false;
    country_error = scan_error = count_error = record_error = 0;
}
static void start(bool passive) {
    expected_passive = passive;
    CHECK(radio_scan_start(passive) == 0);
    CHECK(radio_scan_start(!passive) == ESP_ERR_INVALID_STATE);
    radio_scan_progress_t p;
    CHECK(radio_scan_progress(&p) && p.completed == 0 && p.total == country.nchan);
    radio_ap_t aps[32]; unsigned count, total; int error;
    CHECK(!radio_scan_result(aps, &count, &total, &error));
}
static void results(unsigned completed, unsigned unique, int expected_error) {
    radio_ap_t aps[32]; unsigned count, total; int error;
    CHECK(radio_scan_result(aps, &count, &total, &error));
    CHECK(count == unique && total == unique && error == expected_error);
    for (unsigned i = 1; i < count; ++i) CHECK(aps[i - 1].rssi >= aps[i].rssi);
    radio_scan_progress_t p;
    CHECK(radio_scan_progress(&p) && p.completed == completed);
    CHECK(!available && clears);
}
static void adapter(void) {
    radio_scan_progress_t p;
    CHECK(!radio_scan_progress(&p));
    for (unsigned mode = 0; mode < 2; ++mode) {
        reset(); start(mode != 0); run_worker(); results(11, 12, 0);
        CHECK(calls == 11 && !stops && clears >= calls);
    }
    reset(); country = (wifi_country_t){12, 3}; start(false); run_worker(); results(3, 4, 0);
    CHECK(calls == 3 && channel == 14); /* Use configured channels, never a fixed 1..11 range. */
    reset(); empty_scan = true; start(true); run_worker(); results(11, 0, 0);
    reset(); start(true); radio_scan_cancel(); run_worker(); results(0, 0, 0);
    CHECK(!calls && stops == 1);
    reset(); cancel_channel = 3; start(false); run_worker(); results(2, 3, 0);
    CHECK(calls == 3 && stops == 1);
    reset(); cancel_record = true; start(true); run_worker(); results(0, 1, 0);
    CHECK(calls == 1 && stops == 1);
    reset(); fail_channel = 4; scan_error = -7; start(true); run_worker(); results(3, 4, -7);
    CHECK(calls == 4);
    reset(); count_error = -8; start(false); run_worker(); results(0, 0, -8);
    reset(); record_error = -9; start(true); run_worker(); results(0, 0, -9);
    reset(); task_fail = true; CHECK(radio_scan_start(true) == ESP_ERR_NO_MEM && !worker);
    reset(); country_error = -10; CHECK(radio_scan_start(true) == -10 && !worker);
    reset(); country.schan = 0; CHECK(radio_scan_start(true) == ESP_ERR_INVALID_ARG);
    country = (wifi_country_t){1, 0}; CHECK(radio_scan_start(true) == ESP_ERR_INVALID_ARG);
    country = (wifi_country_t){13, 3}; CHECK(radio_scan_start(true) == ESP_ERR_INVALID_ARG);
    reset(); start(false); run_worker(); results(11, 12, 0); /* Recovery after all error paths. */
}
static radio_ap_t ap(unsigned id, int rssi) {
    radio_ap_t a = {.bssid = {2, 0, 0, 0, (uint8_t)(id >> 8), (uint8_t)id},
                    .rssi = (int8_t)rssi, .channel = 6};
    return a;
}
static void merge(void) {
    wifi_scan_results_t r;
    wifi_scan_results_init(&r);
    for (unsigned i = 0; i < 40; ++i) {
        radio_ap_t a = ap(i, -100 + (int)i);
        CHECK(wifi_scan_results_add(&r, &a));
    }
    CHECK(r.total == 40 && r.count == 32 && r.aps[0].bssid[5] == 39 && r.aps[31].bssid[5] == 8);
    radio_ap_t a = ap(0, -20);
    CHECK(wifi_scan_results_add(&r, &a));
    CHECK(r.total == 40 && r.count == 32 && r.aps[0].bssid[5] == 0);
    a.rssi = -90; memcpy(a.ssid, "revealed", 8); a.ssid_length = 8;
    CHECK(wifi_scan_results_add(&r, &a));
    CHECK(r.aps[0].rssi == -20 && r.aps[0].ssid_length == 8);
    a.rssi = -10; a.ssid_length = 0; memset(a.ssid, 0, sizeof(a.ssid));
    CHECK(wifi_scan_results_add(&r, &a));
    CHECK(r.aps[0].ssid_length == 8 && !memcmp(r.aps[0].ssid, "revealed", 8));
    for (unsigned i = 40; i < WIFI_SCAN_SEEN_MAX; ++i) {
        a = ap(i, -100); CHECK(wifi_scan_results_add(&r, &a));
    }
    CHECK(r.total == WIFI_SCAN_SEEN_MAX);
    a = ap(WIFI_SCAN_SEEN_MAX, -1); CHECK(!wifi_scan_results_add(&r, &a));
    CHECK(r.total == WIFI_SCAN_SEEN_MAX && r.count == 32 && r.aps[0].rssi == -10);
    a = ap(0, -5); CHECK(wifi_scan_results_add(&r, &a)); /* Known identities still update at capacity. */
    wifi_scan_results_init(&r);
    for (unsigned i = 40; i > 0; --i) { a = ap(i, -42); CHECK(wifi_scan_results_add(&r, &a)); }
    CHECK(r.aps[0].bssid[5] == 1 && r.aps[31].bssid[5] == 32); /* Deterministic ties. */
}
int main(void) { adapter(); merge(); printf("Radio scan worker/aggregation: %u checks passed\n", checks); }
