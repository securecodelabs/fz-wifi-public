#include "capture.h"
#include "wifi_frames.h"
#include "wifi_service.h"
#include "commands.h"
#include "test_output.h"
#include "fake_radio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned passed, failed;
static capture_t capture;
static const uint8_t bssid[6] = {2, 0, 0, 0, 0, 1};
static char output[8192], second[8192];
static void write_text(const char *s) { if (strlen(output) + strlen(s) >= sizeof(output)) abort(); strcat(output, s); }
static void write_second(const char *s) { if (strlen(second) + strlen(s) >= sizeof(second)) abort(); strcat(second, s); }
static void flush(void) {}
static const console_output_t out = {write_text, flush}, other = {write_second, flush};
_Noreturn void esp_restart(void) { abort(); }
static void check(const char *name, bool condition) {
    printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    if (condition) ++passed; else ++failed;
}
static void command(const char *text) { output[0] = 0; commands_execute(text, &out); }
static uint32_t le32(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static size_t eapol(uint8_t *p, bool qos, unsigned direction, unsigned flags) {
    memset(p, 0, 512);
    p[0] = qos ? 0x88 : 8; p[1] = (uint8_t)direction;
    memcpy(p + (direction == 1 ? 4 : direction == 2 ? 10 : 16), bssid, 6);
    size_t offset = qos ? 26 : 24;
    const uint8_t llc[] = {0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e};
    memcpy(p + offset, llc, 8); offset += 8;
    p[offset] = 2; p[offset + 1] = 3; p[offset + 3] = 95;
    p[offset + 4] = 2; p[offset + 5] = (uint8_t)(flags >> 8); p[offset + 6] = (uint8_t)flags;
    return offset + 99;
}
static size_t beacon(uint8_t *p) {
    memset(p, 0, 512); p[0] = 0x80; memcpy(p + 16, bssid, 6);
    p[36] = 0; p[37] = 4; memcpy(p + 38, "test", 4); return 42;
}
static void parser_tests(void) {
    uint8_t p[512];
    size_t n = eapol(p, false, 1, 0x88);
    check("uplink EAPOL M1 recognized", wifi_frame_inspect(p, n, bssid).message == 1);
    n = eapol(p, true, 2, 0x108);
    check("QoS downlink EAPOL M2 recognized", wifi_frame_inspect(p, n, bssid).message == 2);
    n = eapol(p, false, 0, 0x388);
    check("three-address EAPOL M3 recognized", wifi_frame_inspect(p, n, bssid).message == 3);
    n = eapol(p, true, 1, 0x308);
    check("EAPOL M4 recognized", wifi_frame_inspect(p, n, bssid).message == 4);
    bool truncated = true;
    for (size_t i = 0; i < n; ++i) if (wifi_frame_inspect(p, i, bssid).kind == FRAME_EAPOL) truncated = false;
    check("every truncated key-frame prefix is rejected", truncated);
    p[n - 1] = 1;
    check("key-data length cannot exceed EAPOL body", wifi_frame_inspect(p, n, bssid).kind == FRAME_INVALID);
    n = eapol(p, false, 1, 0x88); p[4] ^= 2;
    check("unrelated BSSID is ignored", wifi_frame_inspect(p, n, bssid).kind == FRAME_IGNORE);
    n = eapol(p, false, 1, 0x88); p[1] |= 0x40;
    check("encrypted payload is not interpreted as EAPOL", wifi_frame_inspect(p, n, bssid).kind == FRAME_IGNORE);
    n = eapol(p, true, 1, 0x88); p[24] = 0x80;
    check("A-MSDU is not parsed at a guessed LLC offset", wifi_frame_inspect(p, n, bssid).kind == FRAME_IGNORE);
    n = eapol(p, false, 1, 0x88); p[22] = 1;
    check("fragmented payload is ignored", wifi_frame_inspect(p, n, bssid).kind == FRAME_IGNORE);
    n = eapol(p, false, 1, 0x88); p[1] = 3;
    check("WDS frames are outside the capture profile", wifi_frame_inspect(p, n, bssid).kind == FRAME_IGNORE);
    n = eapol(p, false, 1, 0x88); p[31] = 0;
    check("ordinary data is discarded", wifi_frame_inspect(p, n, bssid).kind == FRAME_IGNORE);
    n = beacon(p);
    check("target beacon retained as context", wifi_frame_inspect(p, n, bssid).kind == FRAME_CONTEXT);
    p[37] = 33;
    check("oversized or truncated SSID rejected", wifi_frame_inspect(p, n, bssid).kind == FRAME_INVALID);
    memset(p, 0, 512); p[0] = 0xc0; memcpy(p + 16, bssid, 6);
    check("short deauthentication rejected", wifi_frame_inspect(p, 24, bssid).kind == FRAME_INVALID);
    check("deauthentication evidence retained", wifi_frame_inspect(p, 26, bssid).kind == FRAME_AUTH);
    p[0] = 0xb0; p[30] = 0xff; p[31] = 0xff;
    check("short authentication body rejected", wifi_frame_inspect(p, 29, bssid).kind == FRAME_INVALID);
    check("opaque authentication body retained without guessing IE layout", wifi_frame_inspect(p, 32, bssid).kind == FRAME_AUTH);
    // Deterministic malformed-input sweep for bounds checking and parser stability.
    uint32_t seed = 1;
    for (unsigned trial = 0; trial < 5000; ++trial) {
        for (unsigned i = 0; i < 512; ++i) { seed = seed * 1664525u + 1013904223u; p[i] = (uint8_t)(seed >> 24); }
        (void)wifi_frame_inspect(p, trial % 513, bssid);
    }
    check("5000 arbitrary packet inputs processed", true);
}
static void engine_tests(const char *fixture_path) {
    uint8_t p[512], a[256], b[256];
    capture_begin(&capture, bssid, 6, 1000000, 60, 1700000000);
    check("CRC matches standard CRC32 vector", capture_crc32((const uint8_t *)"123456789", 9) == 0xcbf43926);
    check("ACK before read cannot skip bytes", !capture_ack(&capture, 0));
    size_t size = capture_peek(&capture, a);
    check("PCAP header includes radiotap link type", size == 24 && le32(a) == 0xa1b2c3d4 && le32(a + 20) == 127);
    check("unacknowledged reads are identical", capture_peek(&capture, b) == size && !memcmp(a, b, size));
    check("future ACK rejected", !capture_ack(&capture, 2));
    check("header ACK advances once", capture_ack(&capture, 0) && capture.sequence == 1);
    check("duplicate ACK is idempotent", capture_ack(&capture, 0) && capture.sequence == 1);
    size_t n = beacon(p);
    capture_ingest(&capture, p, n, 6, -42, 1250000);
    capture_ingest(&capture, p, n, 6, -42, 1300000);
    check("repeated beacons are sampled", capture.stats.retained == 1 && capture.stats.filtered == 1);
    size = capture_peek(&capture, a);
    check("PCAP timestamp and original lengths preserved", le32(a) == 1700000000 && le32(a + 4) == 250000 && le32(a + 8) == n + 15);
    check("radiotap contains channel 6 and signed RSSI", a[26] == 0x85 && a[27] == 9 && a[30] == (uint8_t)-42);
    check("original frame bytes preserved", size == n + 31 && !memcmp(a + 31, p, n));
    (void)capture_ack(&capture, 1);
    n = eapol(p, false, 1, 0x108);
    capture_ingest(&capture, p, n, 11, -30, 1400000);
    check("wrong-channel packet discarded", capture.count == 0);
    capture_ingest(&capture, p, CAPTURE_FRAME_MAX + 1, 6, -30, 1400000);
    check("oversized input rejected before dereferencing", capture.stats.invalid == 1);
    for (unsigned i = 0; i < CAPTURE_SLOTS + 3; ++i) capture_ingest(&capture, p, n, 6, -30, 1500000);
    check("queue overflow counted without overwriting evidence", capture.count == CAPTURE_SLOTS && capture.stats.dropped == 3);
    capture_tick(&capture, 61000000);
    check("deadline stops capture while retaining queue", !capture.active && capture.count == CAPTURE_SLOTS);
    capture_begin(&capture, bssid, 6, 0, 10, 0);
    n = beacon(p); capture_ingest(&capture, p, n, 6, -42, 1);
    p[0] = 0x50; capture_ingest(&capture, p, n, 6, -42, 2);
    capture_ingest(&capture, p, n, 6, -42, 3);
    check("probe-response context survives beacon sampling", capture.stats.retained == 2 && capture.stats.filtered == 1);
    capture_begin(&capture, bssid, 6, 0, 10, 0);
    capture.stats.bytes = CAPTURE_BYTE_LIMIT;
    capture_ingest(&capture, p, n, 6, -30, 1);
    check("byte limit stops capture", !capture.active && !strcmp(capture.reason, "byte_limit"));

    capture_begin(&capture, bssid, 6, 1000000, 60, 1700000000);
    n = beacon(p); capture_ingest(&capture, p, n, 6, -42, 1250000);
    n = eapol(p, false, 1, 0x88); capture_ingest(&capture, p, n, 6, -50, 1500000);
    n = eapol(p, true, 2, 0x108); capture_ingest(&capture, p, n, 6, -51, 1600000);
    // A larger record verifies chunk splitting without changing original bytes.
    capture_ingest(&capture, p, 512, 6, -52, 1700000);
    capture_finish(&capture, "stopped");
    FILE *file = fopen(fixture_path, "wb");
    if (!file) abort();
    while ((size = capture_peek(&capture, a)) != 0) {
        if (fwrite(a, 1, size, file) != size || !capture_ack(&capture, capture.sequence)) abort();
    }
    fclose(file);
    check("multi-chunk capture drains to an offline PCAP fixture", capture_drained(&capture) && capture.sequence > 5);
}

static void queue_wrap_tests(void) {
    uint8_t frame[CAPTURE_FRAME_MAX], chunk[CAPTURE_CHUNK_MAX], retry[CAPTURE_CHUNK_MAX];
    uint8_t record[CAPTURE_RECORD_MAX];
    capture_begin(&capture, bssid, 6, 0, 60, 1700000000);
    (void)capture_peek(&capture, chunk); (void)capture_ack(&capture, 0);
    memset(frame, 0, sizeof(frame));
    (void)eapol(frame, false, 1, 0x88);
    for (unsigned i = 0; i < CAPTURE_SLOTS; ++i) {
        frame[sizeof(frame) - 1] = (uint8_t)i;
        capture_ingest(&capture, frame, sizeof(frame), 6, -42, i + 1);
    }
    size_t pending = capture_peek(&capture, chunk);
    capture_ingest(&capture, frame, sizeof(frame), 6, -42, 100);
    check("full queue preserves a partially transferred maximum-size record",
          capture.stats.dropped == 1 && capture_peek(&capture, retry) == pending && !memcmp(chunk, retry, pending));
    bool intact = true;
    for (unsigned i = 0; i < 80; ++i) {
        size_t used = 0;
        while (used < sizeof(record)) {
            size_t n = capture_peek(&capture, chunk);
            if (!n || n > sizeof(record) - used) { intact = false; break; }
            memcpy(record + used, chunk, n); used += n;
            if (!capture_ack(&capture, capture.sequence)) { intact = false; break; }
        }
        frame[sizeof(frame) - 1] = (uint8_t)i;
        if (used != sizeof(record) || memcmp(record + 31, frame, sizeof(frame))) intact = false;
        if (i + CAPTURE_SLOTS < 80) {
            frame[sizeof(frame) - 1] = (uint8_t)(i + CAPTURE_SLOTS);
            capture_ingest(&capture, frame, sizeof(frame), 6, -42, i + 101);
        }
    }
    capture_finish(&capture, "stopped");
    check("maximum-size records survive repeated queue wraparound and chunk boundaries",
          intact && capture_drained(&capture) && capture.stats.retained == 80);
}

static void service_tests(void) {
    command("help capture"); check("help generated from registry includes streaming commands", strstr(output, "capture read <id>") != NULL);
    command("capture start"); check("capture requires a selected target", strstr(output, "select a target") != NULL);
    command("target set ff:ff:ff:ff:ff:ff 6"); check("broadcast target rejected", strstr(output, "invalid unicast") != NULL);
    command("target set 02:00:00:00:00:01 0"); check("invalid channel rejected", strstr(output, "channel must") != NULL);
    command("wifi scan"); check("scan defaults to passive and returns immediately", fake_passive && protocol_equals(output, "OK scan started\r\n"));
    command("wifi scan"); check("overlapping radio jobs rejected", strstr(output, "busy") != NULL);
    fake_scan_complete(); output[0] = 0; wifi_service_poll();
    check("scan completion reports result count", strstr(output, "SCAN done count=1") != NULL);
    command("wifi aps"); check("SSID control characters rendered as hex", strstr(output, "ssid_hex=6c61621b") != NULL && !strchr(output, 27));
    command("target set 02:00:00:00:00:01"); check("target channel inferred from scan", protocol_equals(output, "OK target selected\r\n"));
    command("audit"); check("audit does not claim a proven exploit", strstr(output, "password_strength=untested") != NULL);
    command("capture start 601"); check("capture duration bounded", strstr(output, "usage") != NULL);
    command("capture start 1 1700000000"); check("capture starts with epoch and session ID", strstr(output, "OK capture id=1") != NULL);
    command("target clear"); check("target immutable during capture", strstr(output, "busy") != NULL);
    second[0] = 0; commands_execute("capture read 1 0", &other);
    check("another console cannot consume the stream", strstr(second, "owner mismatch") != NULL);
    command("capture read 2 0"); check("wrong session rejected", strstr(output, "mismatch") != NULL);
    command("capture read 1 0"); char first[8192]; strcpy(first, output);
    command("capture read 1 0"); check("protocol retries return identical chunk", !strcmp(first, output));
    command("capture ack 1 0"); check("protocol ACK accepted", protocol_equals(output, "ACK 1 0\r\n"));
    command("capture ack 1 0"); check("lost ACK reply can be retried", protocol_equals(output, "ACK 1 0\r\n"));
    command("capture read 1 1"); check("empty active capture returns WAIT", protocol_equals(output, "WAIT 1 1\r\n"));
    command("capture close 1"); check("active capture cannot be closed", strstr(output, "active") != NULL);
    fake_now += 1000000;
    uint8_t expired_packet[512]; size_t expired_length = eapol(expired_packet, false, 1, 0x88);
    fake_receive(expired_packet, expired_length, 6, -42); // Expire in callback without a service poll.
    unsigned stops_before_close = fake_capture_stops;
    command("capture read 1 1"); check("expired and drained capture returns END", protocol_equals(output, "END 1 1\r\n"));
    command("capture close 1"); check("drained capture closes", protocol_equals(output, "OK capture closed\r\n"));
    check("close quiesces an expired receiver before releasing the job", fake_capture_stops == stops_before_close + 1);
    command("capture start 60"); check("new capture receives another ID", strstr(output, "id=2") != NULL);
    uint8_t packet[512]; size_t n = eapol(packet, false, 1, 0x88);
    fake_receive(packet, n, 6, -42);
    command("capture status"); check("callback records observations without claiming a full exchange", strstr(output, "eapol=1") && strstr(output, "validation=unvalidated"));
    wifi_service_disconnect(&out);
    command("capture read 2 0"); check("disconnect invalidates old stream ownership", strstr(output, "mismatch") != NULL);
    command("capture start 60"); check("new session can start after disconnect", strstr(output, "id=3") != NULL);
    command("capture discard"); check("explicit discard releases job", protocol_equals(output, "OK capture discarded\r\n"));
    command("deauth status"); check("unsupported driver capability is explicit", strstr(output, "DEAUTH supported=0") != NULL);
    command("wifi scan active"); check("active scan is opt-in", !fake_passive);
    command("stop"); wifi_service_poll();
    command("status"); check("cancelled scan returns to idle", strstr(output, "radio=idle") != NULL);
    fake_radio_error = 123;
    command("capture start"); check("SDK start failure reported", strstr(output, "radio start 123") != NULL);
    fake_radio_error = 0;
    command("status"); check("failed start leaves no capture owner", strstr(output, "radio=idle") != NULL);
}

static void scan_tests(const char *fixture_path) {
    radio_ap_t results[WIFI_AP_MAX] = {0};
    for (unsigned i = 0; i < WIFI_AP_MAX; ++i) {
        results[i].bssid[0] = 2;
        results[i].bssid[5] = (uint8_t)(i + 1);
        results[i].channel = (uint8_t)(i % 14 + 1);
        results[i].rssi = (int8_t)(-30 - 2 * (int)i);
        results[i].auth = 3;
        memset(results[i].ssid, 'z', sizeof(results[i].ssid));
        results[i].ssid_length = sizeof(results[i].ssid);
    }
    results[0].ssid_length = 0; // Hidden name must not expose stale bytes in the array.
    results[WIFI_AP_MAX - 1].channel = 14;
    results[WIFI_AP_MAX - 1].rssi = -90;
    results[WIFI_AP_MAX - 1].auth = 99;
    results[WIFI_AP_MAX - 1].wps = true;
    fake_scan_results(results, WIFI_AP_MAX, 40);
    command("wifi scan");
    command("wifi aps");
    check("in-progress scan exposes no previous result snapshot",
          protocol_equals(output, "APS count=0 total=0 scanning=1\r\nOK aps\r\n"));
    unsigned cancelled = fake_scan_cancels;
    wifi_service_disconnect(&other);
    check("unrelated console disconnect does not cancel a scan", fake_scan_cancels == cancelled);
    second[0] = 0; output[0] = 0;
    fake_scan_complete(); wifi_service_poll();
    check("scan completion routes only to its originating console",
          protocol_equals(output, "SCAN progress completed=11 total=11 channel=11 mode=passive\r\n"
                                  "SCAN done count=32 total=40 cancelled=0 error=0\r\n") && !second[0]);
    command("wifi aps");
    unsigned rows = 0;
    for (const char *p = output; (p = strstr(p, "\r\nAP ")) != NULL; p += 5) ++rows;
    check("full scan lists all 32 retained APs and the larger total",
          rows == 32 && strstr(output, "APS count=32 total=40 scanning=0\r\n") != NULL);
    check("hidden SSID has no stale name bytes",
          strstr(output, "AP 1 bssid=02:00:00:00:00:01 channel=1 rssi=-30 auth=WPA2 auth_id=3 wps=0 ssid_hex=\r\n") != NULL);
    check("scan reports channel 14 and weak signed RSSI accurately",
          strstr(output, "AP 32 bssid=02:00:00:00:00:20 channel=14 rssi=-90 auth=OTHER auth_id=99 wps=1") != NULL);
    char hex[65];
    for (unsigned i = 0; i < 32; ++i) { hex[2 * i] = '7'; hex[2 * i + 1] = 'a'; }
    hex[64] = 0;
    check("maximum-length SSID is emitted without truncation", strstr(output, hex) != NULL);
    FILE *file = fopen(fixture_path, "wb");
    if (!file || fwrite(output, 1, strlen(output), file) != strlen(output) || fclose(file)) abort();

    command("wifi ap 32");
    check("last valid AP index can be inspected", strstr(output, "AP 32 ") && strstr(output, "OK ap\r\n"));
    command("wifi ap 33");
    check("AP index beyond retained scan count is rejected", strstr(output, "error:") != NULL);
    command("target set 02:00:00:00:00:20");
    command("target show");
    check("target infers the selected AP channel rather than the first result channel",
          protocol_equals(output, "TARGET bssid=02:00:00:00:00:20 channel=14\r\n"));

    command("wifi scan");
    fake_radio_error = 55; fake_scan_complete(); output[0] = 0; wifi_service_poll();
    check("scan completion reports SDK failure without publishing partial results",
          protocol_equals(output, "SCAN progress completed=0 total=11 channel=1 mode=passive\r\n"
                                  "SCAN done count=0 total=0 cancelled=0 error=55\r\n"));
    fake_radio_error = 0;
    command("wifi aps");
    check("failed scan removes old AP rows", protocol_equals(output, "APS count=0 total=0 scanning=0\r\nOK aps\r\n"));

    fake_scan_results(NULL, 0, 0);
    command("wifi scan"); fake_scan_complete(); output[0] = 0; wifi_service_poll();
    check("empty successful scan is reported as success",
          protocol_equals(output, "SCAN progress completed=11 total=11 channel=11 mode=passive\r\n"
                                  "SCAN done count=0 total=0 cancelled=0 error=0\r\n"));
    command("wifi aps");
    check("empty scan has a complete empty listing", protocol_equals(output, "APS count=0 total=0 scanning=0\r\nOK aps\r\n"));

    command("wifi scan"); output[0] = 0;
    cancelled = fake_scan_cancels; wifi_service_disconnect(&out); wifi_service_poll();
    check("scan owner disconnect cancels job without a late notification",
          fake_scan_cancels == cancelled + 1 && !output[0]);
    command("status");
    check("disconnected scan returns radio to idle", strstr(output, "radio=idle") != NULL);
}

static void additional_packet_tests(void) {
    uint8_t frame[512], chunk[CAPTURE_CHUNK_MAX];
    size_t length = eapol(frame, true, 2, 0x108);
    memmove(frame + 30, frame + 26, length - 26);
    memset(frame + 26, 0, 4);
    frame[1] |= 0x80; length += 4;
    check("QoS EAPOL with HT control uses the correct payload offset",
          wifi_frame_inspect(frame, length, bssid).message == 2);
    check("truncated HT control cannot be parsed as an EAPOL payload",
          wifi_frame_inspect(frame, 29, bssid).kind == FRAME_INVALID);
    length = eapol(frame, false, 1, 0x380); // Group-key bit pattern, not a pairwise exchange.
    frame_info_t info = wifi_frame_inspect(frame, length, bssid);
    check("group-key EAPOL retained without incrementing pairwise message classification",
          info.kind == FRAME_EAPOL && info.message == 0);

    const uint8_t channels[] = {1, 6, 11, 13, 14};
    const unsigned frequencies[] = {2412, 2437, 2462, 2472, 2484};
    const int8_t signals[] = {-30, -50, -70, -90, -128};
    bool valid = true;
    for (unsigned i = 0; i < sizeof(channels); ++i) {
        capture_begin(&capture, bssid, channels[i], 0, 1, 0);
        (void)capture_peek(&capture, chunk); (void)capture_ack(&capture, 0);
        capture_ingest(&capture, frame, length, channels[i], signals[i], 1);
        size_t size = capture_peek(&capture, chunk);
        unsigned frequency = chunk[26] | ((unsigned)chunk[27] << 8);
        if (size != length + 31 || frequency != frequencies[i] || (int8_t)chunk[30] != signals[i]) valid = false;
    }
    check("PCAP preserves RSSI and channel frequency including the channel 14 special case", valid);
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    parser_tests(); engine_tests(argv[1]); queue_wrap_tests(); service_tests(); scan_tests(argv[2]); additional_packet_tests();
    printf("\n%u passed, %u failed\n", passed, failed);
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
