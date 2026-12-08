#include "wifi_clients.h"
#include "wifi_service.h"
#include "commands.h"
#include "fake_radio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned passed, failed;
static const uint8_t ap[6] = {2, 0, 0, 0, 0, 1}, station[6] = {2, 0, 0, 0, 0, 2};
static char output[8192];
static void write_text(const char *s) {
    if (strlen(output) + strlen(s) >= sizeof(output)) abort();
    strcat(output, s);
}
static void flush(void) {}
static const console_output_t out = {write_text, flush}, other = {write_text, flush};
_Noreturn void esp_restart(void) { abort(); }
static void check(const char *name, bool value) {
    printf("%s %s\n", value ? "PASS" : "FAIL", name);
    if (value) ++passed; else ++failed;
}
static void command(const char *s) { output[0] = 0; commands_execute(s, &out); }
static void packet(uint8_t p[64], bool uplink) {
    memset(p, 0, 64);
    p[0] = 8; p[1] = uplink ? 1 : 2;
    memcpy(p + (uplink ? 4 : 10), ap, 6);
    memcpy(p + (uplink ? 10 : 4), station, 6);
    // Address 3 is a wired destination/source; it must never become the client.
    memset(p + 16, 0x44, 6);
}
static void parser_tests(void) {
    wifi_clients_t c;
    uint8_t p[64];
    wifi_clients_begin(&c, ap, 6, 1000000, 30);
    packet(p, false);
    wifi_clients_ingest(&c, p, 32, 6, -30, 1000001);
    check("downlink uses receiver client address, not wired address", c.count == 1 && !memcmp(c.rows[0].mac, station, 6));
    check("AP signal is not reported as client RSSI", c.rows[0].rx == 1 && !c.rows[0].tx && !c.rows[0].have_rssi);
    packet(p, true); p[1] |= 0x40;
    wifi_clients_ingest(&c, p, 32, 6, -72, 1000002);
    check("encrypted uplink is discovered from its clear header", c.count == 1 && c.rows[0].tx == 1 && c.rows[0].rssi == -72 && c.rows[0].have_rssi);
    packet(p, false);
    wifi_clients_ingest(&c, p, 32, 6, -10, 1000003);
    check("later downlink preserves client RSSI and updates last seen", c.rows[0].rssi == -72 && c.rows[0].last_us == 1000003 && c.rows[0].rx == 2);
    packet(p, true); p[1] |= 8;
    wifi_clients_ingest(&c, p, 32, 6, -65, 1000004);
    check("retry counts observations and updates client signal", c.rows[0].tx == 2 && c.rows[0].rssi == -65);
    c.rows[0].tx = c.rows[0].rx = UINT32_MAX;
    wifi_clients_ingest(&c, p, 32, 6, -64, 1000003);
    packet(p, false); wifi_clients_ingest(&c, p, 32, 6, -10, 1000004);
    check("counters saturate and last seen never regresses", c.rows[0].tx == UINT32_MAX && c.rows[0].rx == UINT32_MAX && c.rows[0].last_us == 1000004);
    wifi_clients_begin(&c, ap, 6, 0, 30);
    packet(p, true);
    for (size_t n = 0; n < 24; ++n) wifi_clients_ingest(&c, p, n, 6, -50, 0);
    wifi_clients_ingest(&c, NULL, 24, 6, -50, 0);
    check("short headers and null pointers are ignored", c.count == 0);
    wifi_clients_ingest(&c, p, 32, 1, -50, 0);
    p[4] ^= 4; wifi_clients_ingest(&c, p, 32, 6, -50, 0);
    check("other channels and BSSIDs are excluded", c.count == 0);
    packet(p, true);
    p[1] = 0; wifi_clients_ingest(&c, p, 32, 6, -50, 0);
    p[1] = 3; wifi_clients_ingest(&c, p, 32, 6, -50, 0);
    check("IBSS and WDS cannot invent client mappings", c.count == 0);
    packet(p, true);
    const uint8_t ignored[] = {0x80, 0x40, 0x50, 0xb0, 0xc0, 0xa0, 0x09, 0xd8};
    for (unsigned i = 0; i < sizeof(ignored); ++i) {
        p[0] = ignored[i]; wifi_clients_ingest(&c, p, 32, 6, -50, 0);
    }
    check("management, nonzero versions and unsupported subtypes excluded", c.count == 0);
    packet(p, true);
    memset(p + 10, 0, 6); wifi_clients_ingest(&c, p, 32, 6, -50, 0);
    memset(p + 10, 0xff, 6); wifi_clients_ingest(&c, p, 32, 6, -50, 0);
    memcpy(p + 10, ap, 6); wifi_clients_ingest(&c, p, 32, 6, -50, 0);
    check("zero, multicast and AP-as-client addresses excluded", c.count == 0);
    packet(p, false); memset(p + 4, 0xff, 6);
    wifi_clients_ingest(&c, p, 32, 6, -50, 0);
    check("broadcast downlink creates no client", c.count == 0);
    packet(p, true); p[0] = 0x88;
    wifi_clients_ingest(&c, p, 25, 6, -50, 0);
    p[1] |= 0x80; wifi_clients_ingest(&c, p, 29, 6, -50, 0);
    check("QoS and HT-control header truncation is rejected", c.count == 0);
    wifi_clients_ingest(&c, p, 30, 6, -50, 1);
    check("complete QoS HT-control header is accepted", c.count == 1 && c.rows[0].tx == 1);
    p[0] = 0xc8; wifi_clients_ingest(&c, p, 30, 6, -51, 2);
    p[0] = 0x48; p[1] = 1; wifi_clients_ingest(&c, p, 24, 6, -52, 3);
    check("QoS null and null traffic reveals awake clients", c.rows[0].tx == 3);
    wifi_clients_begin(&c, ap, 6, 0, 1);
    for (unsigned i = 0; i < WIFI_CLIENT_MAX + 1; ++i) {
        packet(p, true); p[15] = (uint8_t)(i + 2);
        wifi_clients_ingest(&c, p, 32, 6, -50, i);
    }
    check("bounded table retains first 32 identities", c.count == WIFI_CLIENT_MAX && c.overflow == 1 && c.rows[31].mac[5] == 33);
    c.overflow = UINT32_MAX; wifi_clients_ingest(&c, p, 32, 6, -50, 35);
    check("overflow frame counter saturates", c.overflow == UINT32_MAX);
    packet(p, true); wifi_clients_ingest(&c, p, 32, 6, -60, 50);
    check("existing clients update even when full", c.rows[0].tx == 2 && c.rows[0].rssi == -60);
    wifi_clients_ingest(&c, p, 32, 6, -10, 1000000);
    check("exact deadline stops before retaining new observations", !c.active && !strcmp(c.reason, "timeout") && c.rows[0].tx == 2);
    wifi_clients_begin(&c, ap, 1, 0, 600);
    check("new discovery clears rows, counters and signal", c.count == 0 && !c.overflow && !c.rows[0].have_rssi && c.channel == 1);
    wifi_clients_finish(&c, "stopped");
    wifi_clients_tick(&c, 999999999);
    check("explicit stop reason survives later ticks", !strcmp(c.reason, "stopped"));
}
static void service_tests(const char *fixture) {
    uint8_t p[64]; packet(p, true);
    command("clients start"); check("discovery requires a selected target", strstr(output, "select a target") != NULL);
    command("target set 02:00:00:00:00:01 6");
    const char *bad[] = {"clients start 0", "clients start 601", "clients start -1", "clients start 4294967296", "clients start 1 extra", "clients nope"};
    bool rejected = true;
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        command(bad[i]); rejected &= !strncmp(output, "error:", 6);
    }
    check("invalid duration and grammar rejected before radio start", rejected && fake_capture_starts == 0);
    fake_radio_error = -7; command("clients start");
    check("radio start failure reported", strstr(output, "error: radio start -7") != NULL);
    command("status"); check("failed discovery leaves radio idle", strstr(output, "radio=idle") != NULL);
    fake_radio_error = 0; command("clients start 1");
    check("discovery starts asynchronously", !strncmp(output, "OK clients started seconds=1\r\n", strlen("OK clients started seconds=1\r\n")));
    command("status"); check("status identifies discovery radio mode", strstr(output, "radio=discovering") != NULL);
    const char *blocked[] = {"wifi scan", "capture start", "target clear", "target set 02:00:00:00:00:03 1", "clients start", "clients clear"};
    rejected = true;
    for (unsigned i = 0; i < sizeof(blocked) / sizeof(*blocked); ++i) {
        command(blocked[i]); rejected &= strstr(output, "busy") != NULL;
    }
    check("discovery excludes scans, captures, selection changes and restart", rejected);
    fake_receive(p, 32, 6, -55);
    packet(p, false); p[9] = 3; fake_receive(p, 32, 6, -20);
    command("clients list");
    check("live listing labels client evidence and unknown downlink signal", strstr(output, "count=2") && strstr(output, "mac=02:00:00:00:00:02 rssi=-55 tx=1 rx=0") && strstr(output, "mac=02:00:00:00:00:03 rssi=unknown tx=0 rx=1"));
    wifi_service_disconnect(&other); command("clients status");
    check("unrelated console disconnect preserves discovery", strstr(output, "active=1") != NULL);
    fake_now += 1000000; wifi_service_poll();
    command("clients list");
    check("timeout keeps table readable", strstr(output, "active=0 count=2") && strstr(output, "reason=timeout"));
    FILE *f = fopen(fixture, "wb");
    if (!f) abort();
    fputs(output, f); fclose(f);
    command("status"); check("timeout releases radio without stream drain", strstr(output, "radio=idle") != NULL);
    unsigned stops = fake_capture_stops;
    command("clients stop"); check("stopping completed discovery is idempotent", fake_capture_stops == stops && strstr(output, "OK clients stopped"));
    command("capture start 1"); check("capture can follow discovery", strstr(output, "OK capture id=") != NULL);
    command("clients start"); check("capture excludes discovery", strstr(output, "busy") != NULL);
    command("clients stop"); command("capture status");
    check("clients stop does not stop capture", strstr(output, "active=1") != NULL);
    command("capture stop"); command("clients start");
    check("undrained capture still excludes discovery", strstr(output, "busy") != NULL);
    command("capture discard"); command("clients list");
    check("capture does not overwrite discovery table", strstr(output, "count=2") != NULL);
    command("clients start");
    command("clients status"); check("default restart clears table", strstr(output, "active=1 count=0") != NULL);
    packet(p, true); fake_receive(p, 32, 6, -51);
    wifi_service_disconnect(&out); command("clients status");
    check("owner disconnect stops and retains observations", strstr(output, "active=0 count=1") && strstr(output, "reason=disconnect"));
    command("clients start 600");
    commands_execute("clients stop", &other); command("clients status");
    check("either console can explicitly stop discovery", strstr(output, "active=0") && strstr(output, "reason=stopped"));
    command("clients start 600"); command("stop"); command("status");
    check("global stop releases discovery", strstr(output, "radio=idle") != NULL);
    command("clients clear"); command("clients list");
    check("clear removes completed table metadata", strstr(output, "count=0") && strstr(output, "reason=none") && strstr(output, "channel=0"));
    command("clients start"); fake_receive(p, 32, 6, -50);
    command("clients stop"); command("target set 02:00:00:00:00:04 1"); command("clients list");
    check("changing target clears old client mapping", strstr(output, "count=0") != NULL);
    command("wifi scan"); command("clients start");
    check("scan excludes discovery", strstr(output, "busy") != NULL);
    fake_scan_complete(); wifi_service_poll();
    command("clients start"); wifi_service_shutdown(); command("status");
    check("shutdown stops discovery", strstr(output, "radio=idle") != NULL);
    check("discovery never invokes TX or active scanning", fake_tx_calls == 0 && fake_passive);
}
static void guidance_tests(void) {
    uint8_t p[64]; packet(p, true);
    command("help clients");
    check("clients help explains every option and replacement of old numbers",
          strstr(output, "clients start [") && strstr(output, "clients watch [") &&
          strstr(output, "clients status -") && strstr(output, "clients list -") &&
          strstr(output, "clients stop -") && strstr(output, "clients clear -") &&
          strstr(output, "replace the previous list"));
    command("target clear");
    const char *empty[] = {"clients status", "clients list", "clients stop", "clients clear", "clients start", "clients watch"};
    bool missing_target = true;
    for (unsigned i = 0; i < sizeof(empty) / sizeof(*empty); ++i) {
        command(empty[i]);
        missing_target &= strstr(output, "Next: scan") && !strstr(output, "clients watch 30") &&
                          !strstr(output, "capture stream");
    }
    check("every clients option guides missing targets to AP selection", missing_target);
    command("target set 02:00:00:00:00:01 6");
    command("clients clear");
    check("clearing clients suggests fresh discovery instead of stale client IDs",
          strstr(output, "OK clients cleared\r\n") && strstr(output, "clients watch 30") &&
          strstr(output, "clients watch 30") && strstr(output, "clients start 30") && !strstr(output, "deauth"));
    command("clients start 30");
    check("background start suggests status list and stop without claiming automatic results",
          strstr(output, "Next: clients status") && strstr(output, "clients list -") &&
          strstr(output, "clients stop -") && !strstr(output, "automatically") && !strstr(output, "capture stream"));
    fake_receive(p, 32, 6, -55);
    command("clients status");
    check("active status gives discovery controls without proposing a competing capture",
          strstr(output, "active=1 count=1") && strstr(output, "clients stop -") && !strstr(output, "capture stream"));
    command("clients list");
    check("active listing keeps rows and terminator ahead of suggestions",
          strstr(output, "CLIENT 1 mac=") && strstr(output, "OK clients\r\nNext: clients status") &&
          !strstr(output, "capture stream"));
    command("clients clear");
    check("busy clear suggests stopping discovery and preserves its table",
          strstr(output, "error: busy") && strstr(output, "clients stop -"));
    command("clients stop");
    check("stopped background discovery suggests reviewing saved rows before capture",
          strstr(output, "OK clients stopped\r\nNext:") && strstr(output, "clients list -") &&
          strstr(output, "capture stream 60 -") && strstr(output, "enable PuTTY logging first"));
    fake_deauth_supported = false;
    command("clients list");
    check("stock firmware suggests passive capture and refresh without unavailable request",
          strstr(output, "OK clients\r\nNext:") && strstr(output, "capture stream 60 -") &&
          strstr(output, "replaces the list") && strstr(output, "clients list -") && !strstr(output, "deauth"));
    fake_deauth_supported = true;
    command("clients list");
    check("optional backend suggests combined command with current number range and MAC",
          strstr(output, "capture stream 60 deauth 1 -") && strstr(output, "02:00:00:00:00:02; enable logging first") &&
          strstr(output, "enable logging first"));
    command("clients status");
    check("completed status suggests listing retained clients", strstr(output, "active=0 count=1") && strstr(output, "clients list -"));
    command("clients stop");
    check("repeated stop keeps useful saved-list suggestions", strstr(output, "clients list -") && strstr(output, "capture stream 60 -"));
    command("clients watch 1");
    check("watch start gives immediate controls without a premature capture", strstr(output, "clients status -") && strstr(output, "clients stop -") && !strstr(output, "capture stream"));
    fake_receive(p, 32, 6, -55);
    output[0] = 0; fake_now += 1000000; wifi_service_poll();
    check("watch timeout prints suggestions after retained results", strstr(output, "reason=timeout") &&
          strstr(output, "OK clients\r\nNext:") && strstr(output, "capture stream 60 deauth 1 -"));
    output[0] = 0; wifi_service_poll();
    check("completed watch suggestions are printed only once", !output[0]);
    command("clients watch 30"); fake_receive(p, 32, 6, -55);
    command("clients stop");
    const char *next = strstr(output, "Next: clients watch 30");
    check("explicit watch stop prints one set of suggestions", next && !strstr(next + 5, "Next: clients watch 30") && strstr(output, "reason=stopped"));
    command("clients watch 1"); output[0] = 0; fake_now += 1000000; wifi_service_poll();
    check("empty watch timeout suggests rediscovery without a client to target",
          strstr(output, "count=0") && strstr(output, "clients start 30") &&
          strstr(output, "clients watch 30") && !strstr(output, "deauth"));
    command("clients watch 30"); output[0] = 0; wifi_service_disconnect(&out);
    check("disconnected watch emits no late suggestions", !output[0]);
    command("wifi scan"); command("clients list");
    check("clients query during a scan suggests waiting or cancelling", strstr(output, "Next: status - check scan progress") && !strstr(output, "capture stream"));
    fake_scan_complete(); wifi_service_poll();
    command("capture start 30"); command("clients status");
    check("clients query during reliable capture suggests its current read", strstr(output, "Next: capture read ") && !strstr(output, "Next: capture ack ") && !strstr(output, "capture stream"));
    command("capture discard"); command("capture stream 30"); command("clients stop");
    check("clients stop during terminal capture offers active capture controls", strstr(output, "Next: capture stop -") && strstr(output, "Next: capture status -"));
    command("capture status"); check("guidance leaves existing capture active", strstr(output, "active=1") != NULL);
    command("capture discard"); command("clients clear"); command("clients list");
    check("cleared rows never produce a request suggestion", strstr(output, "clients watch 30") && !strstr(output, "deauth"));
    command("clients start 0");
    check("invalid duration has error plus usable discovery suggestions", strstr(output, "error: seconds must be 1..600") && strstr(output, "clients watch 30"));
    check("suggestions never schedule a request", fake_tx_calls == 0);
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    parser_tests(); service_tests(argv[1]); guidance_tests();
    printf("Client discovery tests: %u passed, %u failed\n", passed, failed);
    return failed ? 1 : 0;
}
