#include "deauth.h"
#include "capture.h"
#include "commands.h"
#include "wifi_service.h"
#include "fake_radio.h"
#include "radio_tx_gate.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned passed, failed, original_calls;
static char output[4096];
static const uint8_t ap[6] = {2, 0, 0, 0, 0, 1}, client[6] = {2, 0, 0, 0, 0, 2};
static int task_a, task_b;
static TaskHandle_t task = &task_a;
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return task; }
int ieee80211_raw_frame_sanity_check(wifi_interface_t, const void *, int, bool);
int fzwifi_original_raw_frame_sanity_check(wifi_interface_t interface, const void *p, int n, bool seq) {
    (void)interface; (void)p; (void)n; (void)seq; ++original_calls; return 77;
}
_Noreturn void esp_restart(void) { abort(); }
static void write_text(const char *s) {
    if (strlen(output) + strlen(s) >= sizeof(output)) abort();
    strcat(output, s);
}
static void flush(void) {}
static const console_output_t out = {write_text, flush}, other = {write_text, flush};
static void check(const char *name, bool ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (ok) ++passed; else ++failed;
}
static void command(const char *s) { output[0] = 0; commands_execute(s, &out); }
static void once(uint32_t id, unsigned request) {
    char text[64];
    (void)snprintf(text, sizeof(text), "deauth once %" PRIu32 " 02:00:00:00:00:02 %u", id, request);
    command(text);
}
static uint32_t start(bool ack) {
    command("capture discard");
    command("target set 02:00:00:00:00:01 6");
    command("capture start 60");
    uint32_t id = 0;
    if (sscanf(output, "OK capture id=%" SCNu32, &id) != 1) abort();
    if (ack) {
        char text[64];
        (void)snprintf(text, sizeof(text), "capture read %" PRIu32 " 0", id); command(text);
        (void)snprintf(text, sizeof(text), "capture ack %" PRIu32 " 0", id); command(text);
    }
    return id;
}
static size_t beacon(uint8_t *p, uint8_t caps) {
    const uint8_t rsn[] = {1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
    memset(p, 0, 128); p[0] = 0x80;
    memcpy(p + 10, ap, 6); memcpy(p + 16, ap, 6);
    p[36] = 48; p[37] = sizeof(rsn); memcpy(p + 38, rsn, sizeof(rsn)); p[56] = caps;
    return 58;
}
static void frame_tests(void) {
    uint8_t p[DEAUTH_FRAME_SIZE], copy[DEAUTH_FRAME_SIZE];
    deauth_frame_make(p, ap, client, true);
    check("AP-to-client frame uses client destination and AP source/BSSID", deauth_frame_valid(p, sizeof(p)) &&
          !memcmp(p + 4, client, 6) && !memcmp(p + 10, ap, 6) && !memcmp(p + 16, ap, 6));
    deauth_frame_make(p, ap, client, false);
    check("client-to-AP frame retains AP BSSID", deauth_frame_valid(p, sizeof(p)) &&
          !memcmp(p + 4, ap, 6) && !memcmp(p + 10, client, 6) && !memcmp(p + 16, ap, 6));
    bool sizes = !deauth_frame_valid(NULL, sizeof(p)) && !deauth_frame_valid(p, sizeof(p) + 1);
    for (size_t n = 0; n < sizeof(p); ++n) sizes &= !deauth_frame_valid(p, n);
    check("TX rejects null, truncated and oversized frames", sizes);
    const unsigned fixed[] = {0,1,2,3,22,23,24,25};
    bool mutations = true;
    for (unsigned i = 0; i < sizeof(fixed) / sizeof(fixed[0]); ++i) {
        memcpy(copy, p, sizeof(p)); copy[fixed[i]] ^= 1;
        mutations &= !deauth_frame_valid(copy, sizeof(copy));
    }
    check("TX rejects flags, fragment, duration and reason mutations", mutations);
    p[4] |= 1; check("TX rejects multicast destination", !deauth_frame_valid(p, sizeof(p)));
    deauth_frame_make(p, ap, ap, true); check("TX rejects identical client and AP", !deauth_frame_valid(p, sizeof(p)));
    deauth_frame_make(p, ap, client, true); p[16] ^= 4;
    check("TX rejects unrelated BSSID", !deauth_frame_valid(p, sizeof(p)));
}
static void gate_tests(void) {
    uint8_t p[26], other_frame[26]; deauth_frame_make(p, ap, client, true); memcpy(other_frame, p, 26);
    radio_tx_gate_close();
    check("no grant delegates to original driver check", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, p, 26, true) == 77);
    radio_tx_gate_open(p);
    check("grant is tied to exact frame pointer", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, other_frame, 26, true) == 77);
    check("grant rejects another interface", ieee80211_raw_frame_sanity_check(WIFI_IF_AP, p, 26, true) == 77);
    check("grant requires system sequence handling", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, p, 26, false) == 77);
    check("negative length delegates safely", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, p, -1, true) == 77);
    task = &task_b;
    check("grant cannot be used from another task", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, p, 26, true) == 77);
    task = &task_a;
    check("exact scoped call is accepted", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, p, 26, true) == 0);
    check("grant is consumed once", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, p, 26, true) == 77);
    radio_tx_gate_open(p); p[4] |= 1;
    check("frame mutation still runs validation", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, p, 26, true) == 77);
    p[4] &= 0xfe; radio_tx_gate_close();
    check("closing grant restores driver validation", ieee80211_raw_frame_sanity_check(WIFI_IF_STA, p, 26, true) == 77 && original_calls == 9);
}
static void poll_job(deauth_job_t *job, uint64_t now) {
    fake_now = now;
    deauth_poll(job, now);
}
static void job_tests(void) {
    deauth_job_t j; deauth_clear(&j); fake_tx_calls = 0; fake_tx_error = 0;
    check("zero request ID rejected", deauth_begin(&j, 1, 0, ap, client, 6, 0, 10000000) == DEAUTH_INVALID);
    check("identical endpoints rejected", deauth_begin(&j, 1, 1, ap, ap, 6, 0, 10000000) == DEAUTH_INVALID);
    check("invalid channel rejected", deauth_begin(&j, 1, 1, ap, client, 0, 0, 10000000) == DEAUTH_INVALID);
    check("expired capture rejected", deauth_begin(&j, 1, 1, ap, client, 6, 10, 10) == DEAUTH_INVALID);
    check("overflowing deadline rejected", deauth_begin(&j, 1, 1, ap, client, 6, UINT64_MAX - 1, UINT64_MAX) == DEAUTH_INVALID);
    check("request schedules without synchronous transmission", deauth_begin(&j, 1, 1, ap, client, 6, 0, 10000000) == DEAUTH_NEW && !fake_tx_calls);
    check("identical request is idempotent", deauth_begin(&j, 1, 1, ap, client, 6, 0, 10000000) == DEAUTH_DUPLICATE);
    check("conflicting request is rejected", deauth_begin(&j, 1, 1, client, ap, 6, 0, 10000000) == DEAUTH_CONFLICT);
    check("second request in same capture is rejected", deauth_begin(&j, 1, 2, ap, client, 6, 0, 10000000) == DEAUTH_USED);
    poll_job(&j, 0); poll_job(&j, DEAUTH_INTERVAL_US - 1);
    check("spacing prevents early repeat", fake_tx_calls == 1 && j.accepted == 1);
    poll_job(&j, 900000); poll_job(&j, 900000);
    check("stalled poll does not catch up with a flood", fake_tx_calls == 2);
    for (unsigned i = 1; i <= 4; ++i) poll_job(&j, 900000 + i * DEAUTH_INTERVAL_US);
    poll_job(&j, 1500000);
    check("six calls finish the bounded job", fake_tx_calls == 6 && j.accepted == 6 && !j.active && !strcmp(j.state, "complete"));
    check("completed replay never schedules more TX", deauth_begin(&j, 1, 1, ap, client, 6, 20000000, 10000000) == DEAUTH_DUPLICATE && !j.active);
    deauth_clear(&j); (void)deauth_begin(&j, 2, 1, ap, client, 6, 0, 50000);
    poll_job(&j, 50000); check("capture deadline stops pending job", !j.active && !j.attempted);
    deauth_clear(&j); (void)deauth_begin(&j, 2, 1, ap, client, 6, 0, 10000000);
    poll_job(&j, DEAUTH_TIMEOUT_US); check("hard job deadline stops stalled client", !j.active && !j.attempted);
    deauth_clear(&j); (void)deauth_begin(&j, 2, 1, ap, client, 6, 0, 10000000);
    fake_tx_error = 123; poll_job(&j, 0); poll_job(&j, 100000);
    check("driver error stops and distinguishes acceptance", !j.active && j.attempted == 1 && j.accepted == 0 && j.error == 123);
    fake_tx_error = 0;
    deauth_clear(&j); (void)deauth_begin(&j, 3, 1, ap, client, 6, 0, 10000000);
    fake_tx_delay = 300000; poll_job(&j, 0); poll_job(&j, 300000); poll_job(&j, 399999);
    check("slow driver return is followed by the full inter-frame interval", j.attempted == 1);
    poll_job(&j, 400000);
    check("next send becomes eligible after post-driver spacing", j.attempted == 2);
    deauth_clear(&j); (void)deauth_begin(&j, 4, 1, ap, client, 6, 0, 10000000);
    fake_tx_delay = DEAUTH_TIMEOUT_US; poll_job(&j, 0);
    check("driver crossing the deadline immediately cancels remaining sends", !j.active && j.attempted == 1 && j.accepted == 1 && !strcmp(j.reason, "deadline"));
    fake_tx_delay = 0;
    uint64_t near_end = UINT64_MAX - DEAUTH_TIMEOUT_US;
    deauth_clear(&j); (void)deauth_begin(&j, 5, 1, ap, client, 6, near_end, UINT64_MAX);
    poll_job(&j, UINT64_MAX - 10);
    check("next-send time saturates at deadline without wrapping", j.next_us == UINT64_MAX);
    poll_job(&j, UINT64_MAX);
    check("maximum clock deadline does not permit another send", !j.active && j.attempted == 1);
    fake_now = 1000000;
}
static void pmf_tests(void) {
    uint8_t p[128]; size_t n = beacon(p, 0xc0);
    check("RSN required PMF recognized", wifi_frame_pmf(p, n, ap) == PMF_REQUIRED);
    p[56] = 0x80; check("RSN capable PMF recognized", wifi_frame_pmf(p, n, ap) == PMF_CAPABLE);
    p[56] = 0; check("RSN disabled PMF recognized", wifi_frame_pmf(p, n, ap) == PMF_DISABLED);
    p[56] = 0x40; check("inconsistent PMF flags are unknown", wifi_frame_pmf(p, n, ap) == PMF_UNKNOWN);
    n = beacon(p, 0xc0); bool truncated = true;
    for (size_t i = 0; i < n; ++i) truncated &= wifi_frame_pmf(p, i, ap) == PMF_UNKNOWN;
    check("all truncated RSN prefixes are unknown", truncated);
    p[37] = 18; check("omitted RSN capabilities default to zero", wifi_frame_pmf(p, n - 2, ap) == PMF_DISABLED);
    n = beacon(p, 0xc0); p[44] = 255; p[45] = 255;
    check("pairwise suite count is bounded", wifi_frame_pmf(p, n, ap) == PMF_UNKNOWN);
    n = beacon(p, 0xc0); p[50] = 255;
    check("AKM suite count is bounded", wifi_frame_pmf(p, n, ap) == PMF_UNKNOWN);
    n = beacon(p, 0xc0); p[37] += 2; p[n] = p[n + 1] = 0;
    check("empty PMKID list accepted", wifi_frame_pmf(p, n + 2, ap) == PMF_REQUIRED);
    p[n] = 1; check("truncated PMKID list rejected", wifi_frame_pmf(p, n + 2, ap) == PMF_UNKNOWN);
    n = beacon(p, 0xc0); memcpy(p + n, p + 36, 22);
    check("duplicate RSN is ambiguous", wifi_frame_pmf(p, n + 22, ap) == PMF_UNKNOWN);
    n = beacon(p, 0xc0); p[10] ^= 2;
    check("PMF advertisement must come from the selected AP", wifi_frame_pmf(p, n, ap) == PMF_UNKNOWN);
    n = beacon(p, 0xc0); p[0] = 0x50;
    check("probe-response PMF is parsed", wifi_frame_pmf(p, n, ap) == PMF_REQUIRED);
}
static void pmf_capture_tests(void) {
    static capture_t c;
    uint8_t p[128];
    capture_begin(&c, ap, 6, 0, 60, 0);
    size_t n = beacon(p, 0xc0);
    capture_ingest(&c, p, n, 6, -42, 1);
    p[44] = 255; // Valid IE framing but an unreadable RSN suite count.
    capture_ingest(&c, p, n, 6, -42, 2);
    check("unreadable RSN cannot erase observed required PMF", c.pmf == PMF_REQUIRED);
    n = beacon(p, 0x80); capture_ingest(&c, p, n, 6, -42, 3);
    check("weaker later advertisement cannot erase required PMF in this session", c.pmf == PMF_REQUIRED);
    n = beacon(p, 0); capture_ingest(&c, p, n, 6, -42, 4);
    check("disabled advertisement cannot clear session PMF evidence", c.pmf == PMF_REQUIRED);
    capture_begin(&c, ap, 6, 0, 60, 0);
    check("new capture clears previous PMF observations", c.pmf == PMF_UNKNOWN);
    n = beacon(p, 0x80); capture_ingest(&c, p, n, 6, -42, 1);
    n = beacon(p, 0xc0); capture_ingest(&c, p, n, 11, -42, 2);
    check("wrong-channel advertisement cannot change PMF evidence", c.pmf == PMF_CAPABLE);
    p[16] ^= 4; capture_ingest(&c, p, n, 6, -42, 3);
    check("another BSSID cannot change PMF evidence", c.pmf == PMF_CAPABLE);
}
static void service_tests(void) {
    fake_tx_calls = 0; fake_deauth_supported = false;
    command("deauth status"); check("standard profile reports no TX capability", strstr(output, "supported=0") != NULL);
    once(1, 1); check("unsupported profile refuses request", strstr(output, "UNSUPPORTED") != NULL && !fake_tx_calls);
    fake_deauth_supported = true;
    uint32_t id = start(false);
    once(id, 1); check("capture header must be acknowledged first", strstr(output, "header acknowledged") != NULL);
    id = start(true);
    char request[64]; (void)snprintf(request, sizeof(request), "deauth once %" PRIu32 " 02:00:00:00:00:02 1", id);
    output[0] = 0; commands_execute(request, &other);
    check("another console cannot schedule TX", strstr(output, "owner mismatch") != NULL);
    once(id - 1, 1); check("stale capture ID rejected", strstr(output, "mismatch") != NULL);
    once(id, 1); check("valid command schedules TX", strstr(output, "state=running") != NULL && !fake_tx_calls);
    wifi_service_poll(); once(id, 1); wifi_service_poll();
    check("serial retry does not repeat first TX", fake_tx_calls == 1 && fake_tx_channel == 6);
    once(id, 2); check("only one burst per capture", strstr(output, "only one") != NULL);
    command("deauth stop"); fake_now += 100000; wifi_service_poll();
    check("deauth stop cancels remaining sends", fake_tx_calls == 1 && strstr(output, "state=cancelled"));
    command("capture status"); check("deauth stop leaves capture active", strstr(output, "active=1") != NULL);
    once(id, 1); check("cancelled request replay remains cancelled", strstr(output, "state=cancelled") != NULL);
    const char *stops[] = {"stop", "capture stop", "capture discard"};
    for (unsigned i = 0; i < 3; ++i) {
        id = start(true); once(id, 1); unsigned before = fake_tx_calls;
        command(stops[i]); wifi_service_poll();
        check(stops[i], fake_tx_calls == before);
    }
    id = start(true); once(id, 1); unsigned before = fake_tx_calls;
    wifi_service_disconnect(&other); wifi_service_poll();
    check("unrelated disconnect does not cancel owner job", fake_tx_calls == before + 1);
    wifi_service_disconnect(&out); fake_now += 100000; wifi_service_poll();
    check("owner disconnect cancels remaining sends", fake_tx_calls == before + 1);
    id = start(true); once(id, 1); before = fake_tx_calls;
    wifi_service_shutdown(); wifi_service_poll(); check("reset shutdown cancels pending TX", fake_tx_calls == before);
    id = start(true); once(id, 1); before = fake_tx_calls;
    fake_now += 60000000; wifi_service_poll(); check("capture timeout cancels pending TX", fake_tx_calls == before);
    once(id, 1); check("timed-out request stays idempotent", strstr(output, "state=cancelled") != NULL);
    id = start(true); fake_now += 60000000; once(id, 1);
    check("expired capture cannot start a new request", strstr(output, "error:") != NULL);
    id = start(true); uint8_t p[128]; size_t n = beacon(p, 0xc0);
    fake_receive(p, n, 6, -42); once(id, 1);
    check("PMF-required advertisement prevents request", strstr(output, "PMF not required") != NULL);
    command("capture status"); check("capture reports AP PMF separately", strstr(output, "pmf_ap=required") != NULL);
    id = start(true); once(id, 1); before = fake_tx_calls;
    fake_receive(p, n, 6, -42); wifi_service_poll();
    command("deauth status"); check("new PMF-required evidence cancels pending job", fake_tx_calls == before && strstr(output, "reason=pmf_required"));
    id = start(true); once(id, 1); fake_tx_error = 99; wifi_service_poll(); fake_tx_error = 0;
    command("deauth status"); check("driver failure reported without claiming delivery", strstr(output, "attempted=1 accepted=0 error=99") && strstr(output, "delivery=unverified"));
    command("capture status"); check("driver failure leaves passive capture running", strstr(output, "active=1") != NULL);
    id = start(true); once(id, 1); before = fake_tx_calls;
    n = beacon(p, 0xc0); fake_receive(p, n, 6, -42);
    p[44] = 255; fake_receive(p, n, 6, -42); // Both arrive before the next application poll.
    wifi_service_poll(); command("deauth status");
    check("required PMF still cancels TX after an unreadable advertisement", fake_tx_calls == before && strstr(output, "reason=pmf_required"));
    command("capture discard");
}
// Drain using the public command protocol, without polling the pending TX job.
static bool drain(uint32_t id, uint32_t *sequence, const char *terminal) {
    char text[64];
    for (unsigned chunk = 0; chunk < CAPTURE_SLOTS * (CAPTURE_RECORD_MAX / CAPTURE_CHUNK_MAX + 1) + 1; ++chunk) {
        (void)snprintf(text, sizeof(text), "capture read %" PRIu32 " %" PRIu32, id, *sequence);
        command(text);
        if (strncmp(output, "DATA ", 5)) return !strncmp(output, terminal, strlen(terminal));
        (void)snprintf(text, sizeof(text), "capture ack %" PRIu32 " %" PRIu32, id, *sequence);
        command(text);
        if (strncmp(output, "ACK ", 4)) return false;
        ++*sequence;
    }
    return false;
}
static void byte_limit_tests(void) {
    uint32_t id = start(true), sequence = 1;
    once(id, 1);
    unsigned before = fake_tx_calls;
    uint8_t frame[CAPTURE_FRAME_MAX] = {0};
    frame[0] = 0xb0; // Authentication management frame, retained without context sampling.
    memcpy(frame + 16, ap, sizeof(ap));
    bool transferred = true;
    unsigned records = CAPTURE_BYTE_LIMIT / CAPTURE_RECORD_MAX;
    for (unsigned i = 1; i < records && transferred; ++i) {
        fake_receive(frame, sizeof(frame), 6, -42);
        transferred = drain(id, &sequence, "WAIT ");
    }
    check("byte-limit setup drains records through public read/ACK protocol", transferred);
    fake_receive(frame, sizeof(frame), 6, -42); // Last record that fits; leave it queued.
    fake_receive(frame, sizeof(frame), 6, -42); // Next record would exceed the limit.
    command("capture status");
    check("byte limit stops reception with the final accepted record still queued",
          strstr(output, "active=0 queued=1") && strstr(output, "reason=byte_limit") && strstr(output, "dropped=0"));
    wifi_service_poll(); command("deauth status");
    check("byte limit cancels pending job before any further SDK call",
          fake_tx_calls == before && strstr(output, "state=cancelled reason=capture_ended"));
    check("byte-limit capture remains drainable through END", drain(id, &sequence, "END "));
    char text[64]; (void)snprintf(text, sizeof(text), "capture close %" PRIu32, id); command(text);
    check("drained byte-limit capture can release its owner", strstr(output, "OK capture closed") != NULL);
}
int main(void) {
    frame_tests(); gate_tests(); job_tests(); pmf_tests(); pmf_capture_tests(); service_tests(); byte_limit_tests();
    printf("Deauth/PMF tests: %u passed, %u failed\n", passed, failed);
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
