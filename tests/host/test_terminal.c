#include "commands.h"
#include "test_output.h"
#include "wifi_service.h"
#include "fake_radio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned passed, failed;
static char output[16384], second[16384];
static const uint8_t ap[6] = {2, 0, 0, 0, 0, 1};
static bool pmf_on_header, expire_on_header;
static void inject_required_pmf(void) {
    const uint8_t rsn[] = {1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0xc0,0};
    uint8_t p[58] = {0x80};
    memcpy(p + 10, ap, 6); memcpy(p + 16, ap, 6);
    p[36] = 48; p[37] = sizeof(rsn); memcpy(p + 38, rsn, sizeof(rsn));
    fake_receive(p, sizeof(p), 6, -50);
}
static void write_text(const char *s) {
    if (strlen(output) + strlen(s) >= sizeof(output)) abort();
    strcat(output, s);
    if (strstr(s, "PCAP DATA ")) {
        if (pmf_on_header) { pmf_on_header = false; inject_required_pmf(); }
        if (expire_on_header) { expire_on_header = false; fake_now += 1000000; }
    }
}
static void write_other(const char *s) { if (strlen(second) + strlen(s) >= sizeof(second)) abort(); strcat(second, s); }
static void flush(void) {}
static const console_output_t out = {write_text, flush}, other = {write_other, flush};
_Noreturn void esp_restart(void) { abort(); }
static void check(const char *name, bool ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (ok) ++passed; else ++failed;
}
static void command(const char *s) { output[0] = 0; commands_execute(s, &out); }
static void poll(void) { output[0] = 0; second[0] = 0; wifi_service_poll(); }
static unsigned occurrences(const char *text, const char *needle) {
    unsigned count = 0;
    while ((text = strstr(text, needle)) != NULL) { ++count; text += strlen(needle); }
    return count;
}
static void help_tests(void) {
    const char *groups[] = {"wifi", "target", "clients", "capture", "deauth"};
    for (unsigned i = 0; i < sizeof(groups) / sizeof(*groups); ++i) {
        char query[64], expected[2048], name[96];
        snprintf(query, sizeof(query), "help %s", groups[i]); command(query); strcpy(expected, output);
        command(groups[i]); bool ok = protocol_equals(output, expected);
        snprintf(query, sizeof(query), "%s help", groups[i]); command(query); ok &= protocol_equals(output, expected);
        snprintf(query, sizeof(query), "%s --help", groups[i]); command(query); ok &= protocol_equals(output, expected);
        snprintf(name, sizeof(name), "%s bare/help/--help agree with registry", groups[i]); check(name, ok);
    }
    command("reset --help"); check("reset help does not reboot", strstr(output, "reset -") != NULL);
    check("command help never starts a radio job", !fake_scan_starts && !fake_capture_starts && !fake_tx_calls);
    command("wifi nonsense"); check("invalid subcommand still fails", strstr(output, "error:") != NULL);
}
static void scan_tests(void) {
    command("scan --help"); check("scan help does not scan", !fake_scan_starts && strstr(output, "scan ["));
    command("scan"); check("terminal scan is passive and asynchronous", fake_passive && protocol_equals(output, "OK scan started\r\n"));
    command("target select 1"); check("selection during scan is rejected", strstr(output, "busy") != NULL);
    fake_scan_complete(); poll();
    check("terminal scan prints readable AP results automatically", strstr(output, "type=AP") && strstr(output, "channel=6 rssi=-42 auth=WPA2"));
    check("SSID terminal controls are escaped", strstr(output, "ssid=\"lab\\x1b\"") && !strchr(output, 27));
    check("scan completion goes only to owner", !second[0]);
    command("target select 0"); check("zero scan index rejected", strstr(output, "error:") != NULL);
    command("target select 2"); check("out-of-range scan index rejected", strstr(output, "error:") != NULL);
    command("target select 1"); check("scan index selects AP and shows details", strstr(output, "OK target selected") && strstr(output, "type=AP"));
    command("target show"); check("index selection stores exact BSSID/channel", strstr(output, "bssid=02:00:00:00:00:01 channel=6") != NULL);
    command("wifi scan"); fake_scan_complete(); poll();
    check("machine scan reports progress before the unchanged completion record",
          protocol_equals(output, "SCAN progress completed=11 total=11 channel=11 mode=passive\r\n"
                                  "SCAN done count=1 total=1 cancelled=0 error=0\r\n"));
    command("scan active"); check("terminal active scan must be explicit", !fake_passive);
    command("stop"); poll(); check("cancelled scan does not print stale APs", strstr(output, "cancelled=1") && !strstr(output, "type=AP"));
    command("scan"); wifi_service_disconnect(&out); poll();
    check("disconnected scan has no late readable output", !output[0]);
    command("scan bad"); check("invalid scan flag is rejected", strstr(output, "error:") != NULL);
    radio_ap_t record = {.channel = 6, .rssi = -45, .auth = 3, .ssid_length = 32};
    memcpy(record.bssid, ap, 6); memset(record.ssid, 27, 32);
    fake_scan_results(&record, 1, 1);
    command("scan"); fake_scan_complete(); poll();
    check("maximum escaped SSID is complete", occurrences(output, "\\x1b") == 32);
    command("scan"); fake_radio_error = 9; fake_scan_complete(); poll(); fake_radio_error = 0;
    check("failed terminal scan exposes no old rows", strstr(output, "error=9") && !strstr(output, "type=AP"));
}
static void watch_tests(void) {
    command("clients watch 1"); check("terminal client watch starts", strstr(output, "OK clients started") != NULL);
    uint8_t p[24] = {0x48, 1}; memcpy(p + 4, ap, 6); p[10] = 2; p[15] = 2;
    fake_receive(p, sizeof(p), 6, -60);
    fake_now += 1000000; poll();
    check("watch timeout prints the completed client table", strstr(output, "reason=timeout") && strstr(output, "CLIENT 1 mac=02:00:00:00:00:02 rssi=-60"));
    poll(); check("watch prints results only once", !output[0]);
    command("clients start 1"); fake_now += 1000000; poll();
    check("machine client discovery has no unsolicited table", !output[0]);
    command("clients watch 60"); command("clients stop");
    check("manual watch stop prints partial results", strstr(output, "reason=stopped") && strstr(output, "OK clients\r\n"));
    command("clients watch 60"); output[0] = 0; wifi_service_disconnect(&out);
    check("disconnect suppresses watch notification", !output[0]);
    command("clients watch 60"); output[0] = 0; wifi_service_shutdown();
    check("shutdown suppresses watch notification", !output[0]);
}
static void stream_tests(const char *fixture) {
    command("target set 02:00:00:00:00:01 6");
    command("capture stream 0"); check("stream duration bounds match capture", strstr(output, "error:") != NULL);
    command("deauth once 02:00:00:00:00:02"); check("shortcut requires own terminal stream", strstr(output, "terminal capture stream") != NULL);
    command("capture stream 1 1700000000");
    check("stream identifies AP/channel/time in begin marker", strstr(output, "PCAP BEGIN id=1 bssid=02:00:00:00:00:01 channel=6 epoch=1700000000") != NULL);
    FILE *file = fopen(fixture, "wb"); if (!file) abort(); fputs(output, file);
    fake_deauth_supported = true;
    command("deauth once 02:00:00:00:00:02");
    check("terminal shortcut keeps header delivery prerequisite", strstr(output, "header acknowledged") != NULL);
    poll(); fputs(output, file);
    check("stream emits header automatically one chunk per poll", occurrences(output, "PCAP DATA ") == 1 && strstr(output, "PCAP DATA 1 0 24 "));
    command("capture ack 1 0"); check("manual ACK cannot advance automatic stream", strstr(output, "drains automatically") != NULL);
    command("capture read 1 1"); check("manual read cannot consume automatic stream", strstr(output, "drains automatically") != NULL);
    second[0] = 0; commands_execute("deauth once 02:00:00:00:00:02", &other);
    check("other transport cannot use terminal request shortcut", strstr(second, "terminal capture stream") != NULL);
    command("deauth once 02:00:00:00:00:02"); check("terminal shortcut schedules one bounded job", strstr(output, "capture=1 request=1 state=running") != NULL);
    command("deauth once 02:00:00:00:00:02"); check("repeated shortcut is idempotent", !fake_tx_calls && strstr(output, "request=1 state=running"));
    command("deauth once 02:00:00:00:00:03"); check("shortcut cannot silently select a second client", strstr(output, "conflicts") != NULL);
    uint8_t p[600] = {0xc0}; memcpy(p + 16, ap, 6);
    fake_receive(p, sizeof(p), 6, -50);
    for (unsigned i = 0; i < 3; ++i) { poll(); fputs(output, file); }
    check("packet spanning chunks drains without host ACK", strstr(output, "PCAP DATA 1 3 ") != NULL);
    fake_now += 1000000; poll(); fputs(output, file); fclose(file);
    check("stream ends with sequence and file counts", strstr(output, "PCAP END id=1 sequence=4 records=1 bytes=655 dropped=0 reason=timeout") != NULL);
    check("stream completion prints capture summary", strstr(output, "CAPTURE id=1 active=0 queued=0") != NULL);
    command("status"); check("stream releases owner automatically", strstr(output, "radio=idle") != NULL);
    command("capture stream 60"); poll(); command("capture stop"); poll();
    check("explicit stop completes a valid empty stream", strstr(output, "PCAP END id=2 sequence=1 records=0 bytes=24 dropped=0 reason=stopped") != NULL);
    command("capture stream 60"); poll(); command("capture discard"); poll();
    check("discard cannot produce a successful end marker", !strstr(output, "PCAP END"));
    command("capture stream 60"); poll(); wifi_service_disconnect(&out); poll();
    check("disconnect cannot produce a successful end marker", !strstr(output, "PCAP END"));
    command("capture start 1"); poll(); check("machine capture is never auto-drained", !strstr(output, "PCAP DATA"));
    command("capture discard");
    command("capture stream 1"); poll(); fake_now += 1000000;
    fake_receive(p, sizeof(p), 6, -50); // Deadline expires in callback before service poll.
    unsigned stops = fake_capture_stops; poll();
    check("callback-expired terminal stream quiesces receiver", fake_capture_stops == stops + 1 && strstr(output, "PCAP END"));
    command("clients watch 1");
    check("discovery can immediately follow streamed capture", strstr(output, "OK clients started") != NULL);
    command("clients stop");
}
static void combined_tests(void) {
    const char *start = "capture stream 60 deauth 02:00:00:00:00:02";
    command("target set 02:00:00:00:00:01 6");
    unsigned starts = fake_capture_starts, calls = fake_tx_calls;
    const char *invalid[] = {
        "capture stream 60 deauth", "capture stream 0 deauth 02:00:00:00:00:02",
        "capture stream 601 deauth 02:00:00:00:00:02",
        "capture stream 60 deauth bad", "capture stream 60 deauth 00:00:00:00:00:00",
        "capture stream 60 deauth FF:FF:FF:FF:FF:FF", "capture stream 60 deauth 03:00:00:00:00:02",
        "capture stream 60 deauth 02:00:00:00:00:01",
        "capture stream 60 deauth 02:00:00:00:00:02 4102444801",
        "capture stream 60 deauth 02:00:00:00:00:02 bad",
        "capture start 60 deauth 02:00:00:00:00:02",
        "capture stream 60 other 02:00:00:00:00:02",
    };
    bool rejected = true;
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        command(invalid[i]);
        rejected &= strstr(output, "error:") && fake_capture_starts == starts && fake_tx_calls == calls;
    }
    check("combined command validates every argument before side effects", rejected);
    fake_deauth_supported = false; command(start); fake_deauth_supported = true;
    check("unsupported combined request does not start passive capture", strstr(output, "UNSUPPORTED") && fake_capture_starts == starts);
    command("target clear"); command(start);
    check("combined command requires a selected AP", strstr(output, "select a target") && fake_capture_starts == starts);
    command("target set 02:00:00:00:00:01 6");
    command("clients watch 30"); starts = fake_capture_starts; command(start);
    check("combined command cannot replace discovery", strstr(output, "busy") && fake_capture_starts == starts);
    command("clients stop");
    fake_radio_error = 9; command(start); fake_radio_error = 0;
    bool start_failed = strstr(output, "error: radio start 9") && !strstr(output, "PCAP BEGIN") && !strstr(output, "DEAUTH ");
    poll();
    check("radio start failure schedules no request or stream", start_failed && !output[0] && fake_tx_calls == calls);
    command("status"); check("failed combined start leaves radio idle", strstr(output, "radio=idle") != NULL);

    command("capture stream 60 deauth 02:00:00:00:00:02 1700000000");
    const char *begin = strstr(output, "PCAP BEGIN"), *data = strstr(output, "PCAP DATA"), *job = strstr(output, "DEAUTH supported=1");
    check("single command emits begin and header before scheduling", begin && data && job && begin < data && data < job &&
          strstr(output, "epoch=1700000000") && strstr(output, "request=1 state=running") && fake_tx_calls == calls);
    check("combined command emits only one header chunk", occurrences(output, "PCAP DATA ") == 1);
    second[0] = 0; commands_execute(start, &other);
    check("another console cannot replace the combined capture", strstr(second, "busy") != NULL);
    command("deauth once 02:00:00:00:00:02");
    check("combined request retains idempotent shortcut", strstr(output, "state=running") && fake_tx_calls == calls);
    command("deauth once 02:00:00:00:00:03");
    check("combined request cannot change clients", strstr(output, "conflicts") != NULL);
    poll(); check("combined request sends first call only from service poll", fake_tx_calls == calls + 1);
    poll(); check("combined request retains minimum call spacing", fake_tx_calls == calls + 1);
    for (unsigned i = 1; i < 6; ++i) { fake_now += 100000; poll(); }
    check("combined request retains six-call limit", fake_tx_calls == calls + 6);
    fake_now += 60000000; poll();
    check("stream end automatically reports final request outcome", strstr(output, "PCAP END") && strstr(output, "CAPTURE id=") &&
          strstr(output, "state=complete reason=limit") && strstr(output, "attempted=6 accepted=6"));
    poll(); check("completed combined capture never resends", fake_tx_calls == calls + 6 && !output[0]);

    const char *cancel[] = {"capture stop", "stop", "deauth stop", "capture discard"};
    for (unsigned i = 0; i < sizeof(cancel) / sizeof(*cancel); ++i) {
        command(start); calls = fake_tx_calls; command(cancel[i]); poll();
        char name[96]; snprintf(name, sizeof(name), "%s cancels combined request before first TX", cancel[i]);
        check(name, fake_tx_calls == calls);
        command("capture discard");
    }
    command(start); calls = fake_tx_calls; wifi_service_disconnect(&out); poll();
    check("disconnect cancels combined request without late output", fake_tx_calls == calls && !output[0]);
    command(start); wifi_service_shutdown(); poll();
    check("shutdown cancels combined request", fake_tx_calls == calls);

    pmf_on_header = true; command(start);
    check("combined path checks PMF received during header output", strstr(output, "PMF not required") && fake_tx_calls == calls);
    poll(); check("required PMF before scheduling prevents all calls", fake_tx_calls == calls);
    command("capture discard");
    command(start); inject_required_pmf(); poll();
    command("deauth status");
    check("required PMF after scheduling cancels before first call", strstr(output, "state=cancelled reason=pmf_required") && fake_tx_calls == calls);
    command("capture discard");
    expire_on_header = true; command("capture stream 1 deauth 02:00:00:00:00:02"); poll();
    check("expiry while emitting header schedules no request", fake_tx_calls == calls && strstr(output, "PCAP END"));
    command(start); fake_now += 2000000; poll(); command("deauth status");
    check("stalled combined scheduler retains two-second deadline", strstr(output, "state=cancelled reason=deadline") && fake_tx_calls == calls);
    command("capture discard");
    command(start); fake_tx_error = -7; poll(); fake_tx_error = 0;
    command("capture stop"); poll();
    check("driver error appears in automatic final request summary", strstr(output, "state=error reason=driver") &&
          strstr(output, "attempted=1 accepted=0 error=-7") && fake_tx_calls == calls + 1);
}
static void discover_rows(unsigned count, unsigned first) {
    command("capture discard");
    command("target set 02:00:00:00:00:01 6");
    command("clients start 30");
    for (unsigned i = 0; i < count; ++i) {
        uint8_t p[24] = {0x48, 1};
        memcpy(p + 4, ap, 6); p[10] = 2; p[15] = (uint8_t)(first + i);
        fake_receive(p, sizeof(p), 6, -50);
    }
    command("clients stop");
}
static void client_number_tests(void) {
    fake_deauth_supported = true;
    discover_rows(0, 2);
    unsigned starts = fake_capture_starts, calls = fake_tx_calls;
    command("capture stream 60 deauth 1");
    check("numeric client requires a populated current-target table", strstr(output, "error: invalid client") &&
          fake_capture_starts == starts && fake_tx_calls == calls);
    discover_rows(2, 2);
    command("clients list");
    check("discovered IDs map to the displayed MAC addresses", strstr(output, "CLIENT 1 mac=02:00:00:00:00:02") &&
          strstr(output, "CLIENT 2 mac=02:00:00:00:00:03"));
    starts = fake_capture_starts;
    const char *bad[] = {"0", "3", "33", "-1", "+1", "1x", "1.0", "4294967296", "000000000000000000000"};
    bool rejected = true;
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        char text[64]; snprintf(text, sizeof(text), "capture stream 60 deauth %s", bad[i]); command(text);
        rejected &= strstr(output, "error: invalid client") && fake_capture_starts == starts && fake_tx_calls == calls;
    }
    check("invalid and absent numeric selectors have no capture or TX side effects", rejected);
    fake_deauth_supported = false; command("capture stream 60 deauth 2"); fake_deauth_supported = true;
    check("valid numeric client still requires optional backend", strstr(output, "UNSUPPORTED") && fake_capture_starts == starts);
    command("capture stream 60 deauth 2 1700000000");
    check("combined numeric selection reports the resolved MAC", strstr(output, "client=02:00:00:00:00:03") &&
          strstr(output, "request=1 state=running") && strstr(output, "epoch=1700000000") && fake_tx_calls == calls);
    command("deauth once 2");
    check("short numeric retry is idempotent", strstr(output, "client=02:00:00:00:00:03") && fake_tx_calls == calls);
    command("deauth once 02:00:00:00:00:03");
    check("MAC and number share the same request identity", strstr(output, "request=1 state=running") && fake_tx_calls == calls);
    command("deauth once 1");
    check("another number cannot replace the selected client", strstr(output, "conflicts") && fake_tx_calls == calls);
    poll();
    check("numeric request transmits toward resolved MAC only", fake_tx_calls == calls + 1 &&
          fake_tx_frame[4] == 2 && fake_tx_frame[9] == 3 && !memcmp(fake_tx_frame + 16, ap, 6));
    command("deauth stop"); command("deauth once 2");
    check("cancelled numeric retry never resends", strstr(output, "state=cancelled") && fake_tx_calls == calls + 1);
    command("capture discard"); calls = fake_tx_calls;

    command("capture start 60"); unsigned id = 0;
    if (sscanf(output, "OK capture id=%u", &id) != 1) abort();
    char text[64]; snprintf(text, sizeof(text), "deauth once %u 2 7", id); command(text);
    check("full numeric command retains header prerequisite", strstr(output, "header acknowledged") && fake_tx_calls == calls);
    snprintf(text, sizeof(text), "capture read %u 0", id); command(text);
    snprintf(text, sizeof(text), "capture ack %u 0", id); command(text);
    snprintf(text, sizeof(text), "deauth once %u 2 7", id); command(text);
    check("full command accepts number with explicit request ID", strstr(output, "request=7 state=running") && strstr(output, "client=02:00:00:00:00:03"));
    snprintf(text, sizeof(text), "deauth once %u 02:00:00:00:00:03 7", id); command(text);
    check("full command can retry a numeric request by MAC", strstr(output, "request=7 state=running") && fake_tx_calls == calls);
    snprintf(text, sizeof(text), "deauth once %u 2 7", id); second[0] = 0; commands_execute(text, &other);
    check("numeric full command retains console ownership", strstr(second, "owner mismatch") && fake_tx_calls == calls);
    command("capture discard");

    command("capture stream 60"); command("deauth once 2");
    check("short numeric command retains header prerequisite", strstr(output, "header acknowledged") && fake_tx_calls == calls);
    poll(); command("deauth once 2");
    check("short numeric command creates a request after header", strstr(output, "state=running") && strstr(output, "client=02:00:00:00:00:03"));
    command("capture discard");
    command("clients clear"); starts = fake_capture_starts;
    command("capture stream 60 deauth 2");
    check("cleared client table invalidates numeric selectors", strstr(output, "error: invalid client") && fake_capture_starts == starts);
    command("capture stream 60 deauth 02:ab:00:00:00:fe");
    check("explicit MAC still works without a discovery table", strstr(output, "client=02:AB:00:00:00:FE") && fake_tx_calls == calls);
    command("capture discard");

    discover_rows(32, 2); command("capture stream 60 deauth 32");
    check("last client table number resolves correctly", strstr(output, "client=02:00:00:00:00:21") && fake_tx_calls == calls);
    command("capture discard");
    discover_rows(1, 0x30); command("capture stream 60 deauth 1");
    check("new discovery replaces old numeric mapping", strstr(output, "client=02:00:00:00:00:30") && fake_tx_calls == calls);
    command("capture discard");
    command("clients start 30"); command("capture stream 60 deauth 1");
    check("numeric combined command cannot interrupt discovery", strstr(output, "busy") != NULL);
    command("clients stop"); command("capture stream 60 deauth 1");
    check("new empty discovery never reuses an old row", strstr(output, "error: invalid client") && fake_tx_calls == calls);
    discover_rows(1, 2); command("target set 02:00:00:00:00:04 6"); starts = fake_capture_starts;
    command("capture stream 60 deauth 1");
    check("target change invalidates numeric clients", strstr(output, "error: invalid client") && fake_capture_starts == starts);
    discover_rows(1, 2); command("target set 02:00:00:00:00:01 1"); starts = fake_capture_starts;
    command("capture stream 60 deauth 1");
    check("channel change invalidates numeric clients", strstr(output, "error: invalid client") && fake_capture_starts == starts);
    discover_rows(1, 2);
    radio_ap_t record = {.channel = 6, .auth = 3}; memcpy(record.bssid, ap, 6);
    fake_scan_results(&record, 1, 1); command("scan"); fake_scan_complete(); poll();
    command("target select 1"); starts = fake_capture_starts; command("capture stream 60 deauth 1");
    check("reselecting the same AP requires new client discovery", strstr(output, "error: invalid client") && fake_capture_starts == starts);
    command("target clear"); command("capture stream 60 deauth 1");
    check("numeric selection cannot bypass target requirement", strstr(output, "select a target") && fake_tx_calls == calls);
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    help_tests(); scan_tests(); watch_tests(); stream_tests(argv[1]); combined_tests(); client_number_tests();
    printf("Terminal tests: %u passed, %u failed\n", passed, failed);
    return failed ? 1 : 0;
}
