#include "commands.h"
#include "wifi_service.h"
#include "fake_radio.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char output[32768], second[32768];
static unsigned passed, failed;
static jmp_buf reboot;
static bool allow_reboot;
static const uint8_t ap[6] = {2,0,0,0,0,1};
static void write_text(const char *text) { if (strlen(output) + strlen(text) >= sizeof(output)) abort(); strcat(output, text); }
static void write_second(const char *text) { if (strlen(second) + strlen(text) >= sizeof(second)) abort(); strcat(second, text); }
static void flush(void) {}
static const console_output_t out = {write_text, flush}, other = {write_second, flush};
_Noreturn void esp_restart(void) { if (!allow_reboot) abort(); longjmp(reboot, 1); }
static void command(const char *text) { output[0] = 0; commands_execute(text, &out); }
static void check(const char *text, bool ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", text);
    if (ok) ++passed; else ++failed;
}
static void step(const char *format, unsigned id) {
    char text[64]; snprintf(text, sizeof(text), format, id); command(text);
}
typedef enum {
    EMPTY, SCANNING, SCANNED, SELECTED, DISCOVERING, WATCHING, CLIENTS, CLIENTS32,
    HEAD_NEW, HEAD_READ, HEAD_ACK, DATA_READ, DRAINED, STOPPED_PENDING,
    STREAM_NEW, STREAM_ACK, REQUEST, CANCELLED_REQUEST, PMF, EXPIRED,
    OTHER_CAPTURE, OTHER_STREAM, UNSUPPORTED
} state_t;
static void observe(unsigned count) {
    uint8_t packet[24] = {0x48,1};
    memcpy(packet + 4, ap, 6); packet[10] = 2;
    for (unsigned i = 0; i < count; ++i) { packet[15] = (uint8_t)(i + 2); fake_receive(packet, sizeof(packet), 6, -55); }
}
static unsigned prepare(state_t state) {
    fake_radio_error = 0; fake_deauth_supported = true; fake_now += 1000000;
    wifi_service_disconnect(&out); wifi_service_disconnect(&other); wifi_service_shutdown();
    fake_scan_complete(); wifi_service_poll();
    command("target clear");
    radio_ap_t aps[2] = {{.channel=6, .auth=3, .ssid_length=3}, {.channel=11, .auth=3, .ssid_length=3}};
    memcpy(aps[0].bssid, ap, 6); memcpy(aps[1].bssid, ap, 6); aps[1].bssid[5] = 4;
    memcpy(aps[0].ssid, "lab", 3); memcpy(aps[1].ssid, "two", 3);
    fake_scan_results(aps, state == EMPTY ? 0 : 2, state == EMPTY ? 0 : 2);
    command("wifi scan");
    if (state == SCANNING) return 0;
    fake_scan_complete(); wifi_service_poll();
    if (state == EMPTY || state == SCANNED) return 0;
    command("target select 1");
    if (state == SELECTED) return 0;
    command(state == WATCHING ? "clients watch 30" : "clients start 30");
    observe(state == CLIENTS32 ? 32 : 2);
    if (state == DISCOVERING || state == WATCHING) return 0;
    command("clients stop");
    if (state == UNSUPPORTED) fake_deauth_supported = false;
    if (state == CLIENTS || state == CLIENTS32 || state == UNSUPPORTED) return 0;
    bool stream = state == STREAM_NEW || state == STREAM_ACK || state == REQUEST || state == CANCELLED_REQUEST || state == OTHER_STREAM;
    bool foreign = state == OTHER_CAPTURE || state == OTHER_STREAM;
    const console_output_t *owner = foreign ? &other : &out;
    output[0] = second[0] = 0;
    commands_execute(stream ? "capture stream 30" : "capture start 30", owner);
    unsigned id = 0;
    if (sscanf(foreign ? second : output, "OK capture id=%u", &id) != 1) abort();
    if (foreign || state == HEAD_NEW || state == STREAM_NEW) return id;
    if (stream) wifi_service_poll();
    else {
        step("capture read %u 0", id);
        if (state == HEAD_READ) return id;
        if (state == STOPPED_PENDING) { command("capture stop"); return id; }
        step("capture ack %u 0", id);
    }
    if (state == DATA_READ) {
        uint8_t packet[24] = {0xc0}; memcpy(packet + 16, ap, 6);
        fake_receive(packet, sizeof(packet), 6, -55); step("capture read %u 1", id);
    }
    if (state == DRAINED) command("capture stop");
    if (state == REQUEST || state == CANCELLED_REQUEST) command("deauth once 1");
    if (state == CANCELLED_REQUEST) command("deauth stop");
    if (state == PMF) {
        const uint8_t rsn[] = {1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0xc0,0};
        uint8_t packet[58] = {0x80}; memcpy(packet + 10, ap, 6); memcpy(packet + 16, ap, 6);
        packet[36] = 48; packet[37] = sizeof(rsn); memcpy(packet + 38, rsn, sizeof(rsn));
        fake_receive(packet, sizeof(packet), 6, -55);
    }
    if (state == EXPIRED) fake_now += 31000000;
    return id;
}
static unsigned suggestions(char commands[40][64]) {
    unsigned count = 0;
    const char *line = output;
    while ((line = strstr(line, "Next: ")) != NULL) {
        if (line != output && line[-1] != '\n') abort();
        const char *end = strstr(line, " - ");
        if (!end || end > strchr(line, '\n') || count == 40) abort();
        size_t length = (size_t)(end - line - 6);
        if (!length || length >= 64) abort();
        memcpy(commands[count], line + 6, length); commands[count++][length] = 0;
        line = end + 3;
    }
    return count;
}
typedef struct { state_t state; const char *command; } test_case_t;
static void matrix(void) {
    const test_case_t cases[] = {
        {EMPTY,"show"},{EMPTY,"show bad"},{EMPTY,"status"},{EMPTY,"status bad"},{EMPTY,"stop"},
        {EMPTY,"audit"},{EMPTY,"unknown"},{EMPTY,""},{EMPTY," show"},{EMPTY,"show "},
        {EMPTY,"help"},{EMPTY,"help show"},{EMPTY,"help reset"},{EMPTY,"help help"},{EMPTY,"help status"},
        {EMPTY,"help scan"},{EMPTY,"help stop"},{EMPTY,"help audit"},{EMPTY,"help unknown"},{EMPTY,"help too many"},
        {EMPTY,"show --help"},{EMPTY,"reset --help"},{EMPTY,"reset bad"},
        {EMPTY,"wifi"},{EMPTY,"wifi help"},{EMPTY,"wifi --help"},{EMPTY,"help wifi"},
        {EMPTY,"target"},{EMPTY,"target help"},{EMPTY,"target --help"},{EMPTY,"help target"},
        {EMPTY,"clients"},{EMPTY,"clients help"},{EMPTY,"clients --help"},{EMPTY,"help clients"},
        {EMPTY,"capture"},{EMPTY,"capture help"},{EMPTY,"capture --help"},{EMPTY,"help capture"},
        {EMPTY,"deauth"},{EMPTY,"deauth help"},{EMPTY,"deauth --help"},{EMPTY,"help deauth"},
        {EMPTY,"scan"},{EMPTY,"scan passive"},{EMPTY,"scan active"},{EMPTY,"scan bad"},
        {EMPTY,"wifi scan"},{EMPTY,"wifi scan passive"},{EMPTY,"wifi scan active"},{EMPTY,"wifi scan bad"},
        {EMPTY,"wifi aps"},{SCANNED,"wifi aps"},{SCANNED,"wifi ap 1"},{SCANNED,"wifi ap 0"},
        {SCANNED,"target select 1"},{SCANNED,"target select 2"},{SCANNED,"target select 3"},
        {SCANNED,"target set 02:00:00:00:00:01"},{EMPTY,"target set 02:00:00:00:00:01 6"},
        {EMPTY,"target set 02:00:00:00:00:01"},{EMPTY,"target set bad 6"},{EMPTY,"target set 02:00:00:00:00:01 0"},
        {EMPTY,"target show"},{CLIENTS,"target show"},{CLIENTS,"target clear"},{CLIENTS,"target select 1"},
        {SELECTED,"clients start"},{SELECTED,"clients start 1"},{SELECTED,"clients start 600"},
        {SELECTED,"clients watch"},{SELECTED,"clients watch 1"},{SELECTED,"clients watch 600"},
        {EMPTY,"clients start"},{SELECTED,"clients start 0"},{SELECTED,"clients watch 601"},
        {EMPTY,"clients status"},{SELECTED,"clients list"},{CLIENTS,"clients status"},{CLIENTS,"clients list"},
        {CLIENTS,"clients stop"},{CLIENTS,"clients clear"},{DISCOVERING,"clients clear"},
        {DISCOVERING,"clients status"},{DISCOVERING,"clients list"},{DISCOVERING,"clients stop"},
        {WATCHING,"clients stop"},{WATCHING,"stop"},{CLIENTS32,"clients list"},{UNSUPPORTED,"clients list"},
        {SCANNING,"status"},{SCANNING,"stop"},{SCANNING,"clients start"},{SCANNING,"target select 1"},
        {SELECTED,"audit"},{SELECTED,"capture start"},{SELECTED,"capture start 1"},
        {SELECTED,"capture start 600 1700000000"},{SELECTED,"capture stream"},{SELECTED,"capture stream 1"},
        {SELECTED,"capture stream 60 1700000000"},{CLIENTS,"capture stream 60 deauth 1"},
        {CLIENTS,"capture stream 60 deauth 2 1700000000"},
        {CLIENTS,"capture stream 60 deauth 02:00:00:00:00:02"},
        {CLIENTS,"capture stream 60 deauth 02:00:00:00:00:02 1700000000"},
        {SELECTED,"capture stream 60 deauth 1"},{UNSUPPORTED,"capture stream 60 deauth 1"},
        {SELECTED,"capture start 0"},{SELECTED,"capture stream 601"},{EMPTY,"capture start"},
        {HEAD_NEW,"capture status"},{HEAD_NEW,"capture read %u 0"},{HEAD_NEW,"capture ack %u 0"},
        {HEAD_READ,"capture read %u 0"},{HEAD_READ,"capture ack %u 0"},{HEAD_READ,"capture ack %u 9"},
        {HEAD_ACK,"capture ack %u 0"},{HEAD_ACK,"capture read %u 1"},{DATA_READ,"capture ack %u 1"},
        {DRAINED,"capture read %u 1"},{DRAINED,"capture close %u"},{HEAD_ACK,"capture close %u"},
        {HEAD_NEW,"capture stop"},{HEAD_NEW,"capture discard"},{STOPPED_PENDING,"capture status"},
        {STREAM_NEW,"capture read %u 0"},{STREAM_NEW,"capture status"},{STREAM_ACK,"capture status"},
        {STREAM_ACK,"capture stop"},{STREAM_ACK,"capture discard"},{OTHER_CAPTURE,"capture read %u 0"},
        {OTHER_CAPTURE,"capture discard"},{OTHER_CAPTURE,"capture status"},{OTHER_STREAM,"capture status"},
        {EMPTY,"deauth status"},{EMPTY,"deauth stop"},{EMPTY,"deauth once 1"},{EMPTY,"deauth once bad"},
        {HEAD_NEW,"deauth once %u 1 1"},{HEAD_ACK,"deauth once %u 1 1"},
        {HEAD_ACK,"deauth once %u 02:00:00:00:00:02 1"},{STREAM_ACK,"deauth once 1"},
        {STREAM_ACK,"deauth once 02:00:00:00:00:02"},{REQUEST,"deauth status"},{REQUEST,"deauth stop"},
        {REQUEST,"deauth once 1"},{REQUEST,"deauth once 2"},{CANCELLED_REQUEST,"deauth once 1"},
        {PMF,"capture status"},{PMF,"deauth once %u 1 1"},{EXPIRED,"capture status"},
        {EXPIRED,"deauth once %u 1 1"},{OTHER_CAPTURE,"deauth once %u 1 1"},
        {CLIENTS,"nonsense"},{HEAD_NEW,"help capture"},{DISCOVERING,"help clients"}
    };
    for (unsigned c = 0; c < sizeof(cases) / sizeof(*cases); ++c) {
        unsigned id = prepare(cases[c].state);
        step(cases[c].command, id);
        char choices[40][64]; unsigned count = suggestions(choices);
        bool ok = count > 0;
        // Re-create the original state for every proposed action. Session IDs can
        // advance, so extract its newly printed concrete command on each repeat.
        for (unsigned i = 0; i < count; ++i) {
            id = prepare(cases[c].state); step(cases[c].command, id);
            unsigned current = suggestions(choices);
            if (current != count) { ok = false; break; }
            char next[64]; strcpy(next, choices[i]);
            command(next);
            bool accepted = !strstr(output, "error:") && !strstr(output, "UNSUPPORTED");
            if (!accepted) printf("  unusable suggestion: %s after %s (state %u)\n", next, cases[c].command, cases[c].state);
            ok &= accepted;
        }
        char name[160]; snprintf(name, sizeof(name), "all suggestions executable after %s (state %u)", cases[c].command, cases[c].state);
        check(name, ok);
    }
}
static void boundaries(void) {
    prepare(SCANNED); command("target select 1");
    check("selection suggests discovery and passive capture without undiscovered client", strstr(output,"Next: clients watch 30") && strstr(output,"Next: capture stream 60 -") && !strstr(output,"deauth") && !strstr(output,"<"));
    prepare(HEAD_NEW); command("capture status");
    check("new reliable capture proposes reading but never premature ACK or request", strstr(output,"Next: capture read ") && !strstr(output,"Next: capture ack ") && !strstr(output,"Next: deauth once "));
    unsigned id = prepare(HEAD_READ); command("capture status");
    check("pending DATA proposes its actual ACK without advancing sequence", strstr(output,"Next: capture ack ") && !strstr(output,"Next: capture read "));
    step("capture read %u 0", id); check("printing suggestions does not consume pending DATA", strstr(output,"DATA ") && strstr(output," 0 24 "));
    prepare(DRAINED); command("capture status");
    check("close is suggested only for the drained current session", strstr(output,"Next: capture close ") && !strstr(output,"Next: capture read ") && !strstr(output,"Next: capture ack "));
    prepare(OTHER_CAPTURE); command("capture status");
    check("other console receives no read ACK close discard or request suggestion", !strstr(output,"Next: capture read ") && !strstr(output,"Next: capture ack ") && !strstr(output,"Next: capture close ") && !strstr(output,"Next: capture discard") && !strstr(output,"Next: deauth once "));
    const state_t blocked[] = {STREAM_NEW, PMF, EXPIRED, REQUEST, CANCELLED_REQUEST};
    for (unsigned i = 0; i < sizeof(blocked)/sizeof(*blocked); ++i) {
        prepare(blocked[i]); command("capture status");
        check("request suggestions respect header PMF deadline and one-request limit", !strstr(output,"Next: deauth once "));
    }
    prepare(STREAM_ACK); command("capture status");
    check("eligible live stream proposes concrete observed clients", strstr(output,"Next: deauth once 1 -") && strstr(output,"Next: deauth once 2 -") && !strstr(output,"<client>"));
    prepare(UNSUPPORTED); command("clients list");
    check("unsupported backend never suggests a request", !strstr(output,"deauth"));
    prepare(CLIENTS); command("clients clear");
    check("clear removes all numbered request suggestions", !strstr(output,"deauth"));
    prepare(CLIENTS); command("target set 02:00:00:00:00:01 6");
    check("reselecting the same AP invalidates numbered suggestions", !strstr(output,"deauth"));
    prepare(SCANNING); output[0] = 0; fake_scan_complete(); wifi_service_poll();
    check("scan completion suggests only existing AP numbers", strstr(output,"Next: target select 1 -") && strstr(output,"Next: target select 2 -") && !strstr(output,"Next: clients "));
    output[0] = 0; wifi_service_poll(); check("scan completion guidance prints once", !output[0]);
    prepare(WATCHING); output[0] = 0; fake_now += 31000000; wifi_service_poll();
    check("watch completion proposes observed client choices after the table", strstr(output,"OK clients\r\nNext:") && strstr(output,"Next: capture stream 60 deauth 2 -"));
    output[0] = 0; wifi_service_poll(); check("watch completion guidance prints once", !output[0]);
    prepare(WATCHING); output[0] = second[0] = 0; commands_execute("clients stop", &other);
    check("cross-console stop guides both the watch owner and the caller", strstr(output,"Next: clients watch") && strstr(second,"Next: clients watch"));
    prepare(STREAM_ACK); output[0] = 0; fake_now += 31000000; wifi_service_poll();
    check("terminal completion restores idle choices after its final status", strstr(output,"PCAP END") && strstr(output,"Next: clients watch") && !strstr(output,"Next: deauth once "));
    output[0] = 0; wifi_service_poll(); check("terminal completion guidance prints once", !output[0]);
    prepare(WATCHING); output[0] = 0; wifi_service_disconnect(&out); wifi_service_poll();
    check("disconnected owners receive no late guidance", !output[0]);
    prepare(EMPTY); allow_reboot = true;
    if (!setjmp(reboot)) command("reset");
    check("reset acknowledges without commands for the disappearing session", !strcmp(output,"restarting\r\n"));
    allow_reboot = false; prepare(EMPTY); output[0] = 0; commands_print_ready(&out);
    check("fresh startup provides immediately usable scan and help", strstr(output,"Next: scan -") && strstr(output,"Next: help -") && !strstr(output,"Next: clients "));
}
int main(void) {
    matrix(); boundaries();
    printf("Guidance tests: %u passed, %u failed\n", passed, failed);
    return failed ? 1 : 0;
}
