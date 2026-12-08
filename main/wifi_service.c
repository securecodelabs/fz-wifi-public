#include "wifi_service.h"
#include "wifi_radio.h"
#include "wifi_clients.h"
#include "capture.h"
#include "deauth.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static radio_ap_t aps[WIFI_AP_MAX];
static unsigned ap_count, ap_total;
static bool scanning, scan_cancelled, target_valid, receiving;
static bool scan_progress_reported;
static radio_scan_progress_t last_scan_progress;
static uint8_t target[6], target_channel;
static const console_output_t *scan_owner, *capture_owner;
static capture_t capture;
static uint32_t session;
static deauth_job_t deauth;
static uint32_t deauth_eapol_start;
static wifi_clients_t clients;
static bool observing;
static const console_output_t *clients_owner;
static bool scan_pretty, clients_watch, terminal_stream;
static void clients_command(int argc, const char *const *argv, const console_output_t *out);
static void stream_poll(void);
static void deauth_command(int argc, const char *const *argv, const console_output_t *out);
static void deauth_status(const console_output_t *out);

static void reply(const console_output_t *out, const char *format, ...) {
    char text[640];
    va_list args;
    va_start(args, format);
    (void)vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    out->write(text);
}
static bool number(const char *text, uint32_t max, uint32_t *value) {
    uint32_t result = 0;
    if (!*text) return false;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9') return false;
        unsigned digit = (unsigned)(*text - '0');
        if (result > max / 10 || (result == max / 10 && digit > max % 10)) return false;
        result = result * 10 + digit;
    }
    *value = result;
    return true;
}
static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static bool mac_parse(const char *text, uint8_t *mac) {
    if (strlen(text) != 17) return false;
    unsigned nonzero = 0;
    for (unsigned i = 0; i < 6; ++i) {
        int a = hex_digit(text[i * 3]), b = hex_digit(text[i * 3 + 1]);
        if (a < 0 || b < 0 || (i < 5 && text[i * 3 + 2] != ':')) return false;
        mac[i] = (uint8_t)((a << 4) | b);
        nonzero |= mac[i];
    }
    return nonzero && !(mac[0] & 1);
}
static bool client_resolve(const char *text, uint8_t *mac) {
    // Explicit MACs remain usable without discovery. Numbers belong to the current AP's table.
    if (strchr(text, ':')) return mac_parse(text, mac) && memcmp(mac, target, 6);
    uint32_t index;
    if (!number(text, WIFI_CLIENT_MAX, &index) || !index || !target_valid) return false;
    radio_lock();
    bool valid = index <= clients.count && clients.channel == target_channel &&
                 !memcmp(clients.bssid, target, 6);
    if (valid) memcpy(mac, clients.rows[index - 1].mac, 6);
    radio_unlock();
    return valid;
}
static void mac_text(char *text, const uint8_t *mac) {
    (void)snprintf(text, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
                   (unsigned)mac[0], (unsigned)mac[1], (unsigned)mac[2],
                   (unsigned)mac[3], (unsigned)mac[4], (unsigned)mac[5]);
}
static const char *auth_name(unsigned auth) {
    const char *names[] = {"OPEN", "WEP", "WPA", "WPA2", "WPA/WPA2", "ENTERPRISE", "WPA3", "WPA2/WPA3", "WAPI", "OWE"};
    return auth < sizeof(names) / sizeof(names[0]) ? names[auth] : "OTHER";
}
static void print_ap(const console_output_t *out, unsigned index) {
    const radio_ap_t *ap = &aps[index];
    char mac[18], ssid[129];
    mac_text(mac, ap->bssid);
    // Render SSIDs as hex, avoiding terminal control sequences and ambiguous whitespace.
    for (unsigned i = 0; i < ap->ssid_length; ++i) (void)snprintf(ssid + 2 * i, 3, "%02x", ap->ssid[i]);
    ssid[2 * ap->ssid_length] = '\0';
    reply(out, "AP %u bssid=%s channel=%u rssi=%d auth=%s auth_id=%u wps=%u ssid_hex=%s\r\n",
          index + 1, mac, ap->channel, ap->rssi, auth_name(ap->auth), ap->auth, ap->wps ? 1u : 0u, ssid);
}
static void print_ap_pretty(const console_output_t *out, unsigned index) {
    const radio_ap_t *ap = &aps[index];
    char mac[18], ssid[129];
    mac_text(mac, ap->bssid);
    size_t used = 0;
    for (unsigned i = 0; i < ap->ssid_length; ++i) {
        unsigned c = ap->ssid[i];
        if (c >= 32 && c <= 126 && c != '\\' && c != '"') ssid[used++] = (char)c;
        else { (void)snprintf(ssid + used, 5, "\\x%02x", c); used += 4; }
    }
    ssid[used] = 0;
    reply(out, "%u type=AP bssid=%s channel=%u rssi=%d auth=%s ssid=\"%s\"\r\n",
          index + 1, mac, ap->channel, ap->rssi, auth_name(ap->auth), ssid);
}
static bool busy(void) { return scanning || observing || capture_owner != NULL; }
bool wifi_service_prompt_ready(const console_output_t *out) {
    return scan_owner != out && !(clients_watch && clients_owner == out) &&
           !(terminal_stream && capture_owner == out);
}
static void receive_clients(const uint8_t *frame, size_t length, uint8_t channel, int8_t rssi, uint64_t now) {
    wifi_clients_ingest(&clients, frame, length, channel, rssi, now); // Adapter holds the lock.
}
static void finish_clients(const char *reason, const console_output_t *command_out) {
    const console_output_t *owner = clients_owner;
    if (observing) { radio_capture_stop(); observing = false; }
    radio_lock();
    wifi_clients_tick(&clients, radio_now_us());
    if (clients.active) wifi_clients_finish(&clients, reason);
    radio_unlock();
    clients_owner = NULL;
    if (clients_watch && owner && strcmp(reason, "disconnect") && strcmp(reason, "reset")) {
        const char *args[] = {"clients", "list"};
        clients_command(2, args, owner);
        if (owner != command_out) wifi_service_suggest(owner);
    }
    clients_watch = false;
}
static void receive(const uint8_t *frame, size_t length, uint8_t channel, int8_t rssi, uint64_t now) {
    capture_ingest(&capture, frame, length, channel, rssi, now); // Adapter holds the short capture lock.
}
static void finish_capture(const char *reason) {
    deauth_cancel(&deauth, reason);
    if (receiving) { radio_capture_stop(); receiving = false; }
    radio_lock();
    capture_finish(&capture, reason);
    radio_unlock();
}
static void capture_status(const console_output_t *out) {
    radio_lock();
    capture_stats_t stats = capture.stats;
    bool active = capture.active;
    unsigned queued = capture.count;
    const char *reason = capture.reason ? capture.reason : "none";
    uint32_t sequence = capture.sequence;
    wifi_pmf_t pmf = capture.pmf;
    radio_unlock();
    reply(out, "CAPTURE id=%" PRIu32 " active=%u queued=%u sequence=%" PRIu32 " reason=%s seen=%" PRIu32
          " retained=%" PRIu32 " bytes=%" PRIu32 " dropped=%" PRIu32 " invalid=%" PRIu32 " filtered=%" PRIu32
          " eapol=%" PRIu32 " m1=%" PRIu32 " m2=%" PRIu32 " m3=%" PRIu32 " m4=%" PRIu32 " validation=unvalidated pmf_ap=%s\r\n",
          session, active ? 1u : 0u, queued, sequence, reason, stats.seen, stats.retained, stats.bytes,
          stats.dropped, stats.invalid, stats.filtered, stats.eapol,
          stats.messages[0], stats.messages[1], stats.messages[2], stats.messages[3], wifi_pmf_name(pmf));
}
static void report_scan_progress(void) {
    radio_scan_progress_t p;
    if (!scan_owner || !radio_scan_progress(&p)) return;
    if (scan_progress_reported && p.completed == last_scan_progress.completed &&
        p.total == last_scan_progress.total && p.channel == last_scan_progress.channel &&
        p.passive == last_scan_progress.passive) return;
    reply(scan_owner, "SCAN progress completed=%u total=%u channel=%u mode=%s\r\n",
          p.completed, p.total, p.channel, p.passive ? "passive" : "active");
    last_scan_progress = p;
    scan_progress_reported = true;
}
void wifi_service_poll(void) {
    if (observing) {
        radio_lock();
        wifi_clients_tick(&clients, radio_now_us());
        bool active = clients.active;
        radio_unlock();
        if (!active) finish_clients("timeout", NULL);
    }
    if (scanning) {
        report_scan_progress();
        int error;
        if (radio_scan_result(aps, &ap_count, &ap_total, &error)) {
            report_scan_progress(); // Completion may have arrived since the first snapshot.
            scanning = false;
            if (scan_cancelled || error) ap_count = ap_total = 0;
            if (scan_owner) reply(scan_owner, "SCAN done count=%u total=%u cancelled=%u error=%d\r\n",
                                  ap_count, ap_total, scan_cancelled ? 1u : 0u, error);
            if (scan_owner && scan_pretty && !scan_cancelled && !error) {
                for (unsigned i = 0; i < ap_count; ++i) print_ap_pretty(scan_owner, i);
            }
            const console_output_t *owner = scan_owner;
            scan_pretty = false;
            scan_owner = NULL;
            if (owner) wifi_service_suggest(owner);
        }
    }
    if (receiving) {
        radio_lock();
        capture_tick(&capture, radio_now_us());
        bool active = capture.active;
        radio_unlock();
        if (!active) { deauth_cancel(&deauth, "capture_ended"); radio_capture_stop(); receiving = false; }
    }
    radio_lock();
    bool active = capture.active;
    wifi_pmf_t pmf = capture.pmf;
    radio_unlock();
    if (!active || !capture_owner) deauth_cancel(&deauth, "capture_ended");
    if (pmf == PMF_REQUIRED) deauth_cancel(&deauth, "pmf_required");
    deauth_poll(&deauth, radio_now_us());
    stream_poll();
}
void wifi_service_disconnect(const console_output_t *out) {
    if (clients_owner == out) finish_clients("disconnect", NULL);
    if (scan_owner == out) {
        radio_scan_cancel();
        scan_cancelled = true;
        scan_owner = NULL;
    }
    if (capture_owner == out) {
        finish_capture("disconnect");
        capture_owner = NULL; // A new USB session must not inherit the old stream.
        terminal_stream = false;
    }
}
void wifi_service_shutdown(void) {
    if (scanning) radio_scan_cancel();
    if (observing) finish_clients("reset", NULL);
    finish_capture("reset");
    scan_owner = capture_owner = NULL;
    terminal_stream = false;
}
static void target_command(int argc, const char *const *argv, const console_output_t *out) {
    if (argc == 2 && !strcmp(argv[1], "show")) {
        if (!target_valid) { out->write("TARGET none\r\n"); return; }
        char mac[18]; mac_text(mac, target);
        reply(out, "TARGET bssid=%s channel=%u\r\n", mac, target_channel);
        return;
    }
    if (busy()) { out->write("error: busy; stop and close or discard the capture first\r\n"); return; }
    if (argc == 2 && !strcmp(argv[1], "clear")) {
        memset(&clients, 0, sizeof(clients)); // No receiver can run while idle.
        target_valid = false; out->write("OK target cleared\r\n"); return;
    }
    uint32_t index;
    if (argc == 3 && !strcmp(argv[1], "select") && number(argv[2], ap_count, &index) && index) {
        memcpy(target, aps[index - 1].bssid, 6);
        target_channel = aps[index - 1].channel; target_valid = true;
        memset(&clients, 0, sizeof(clients));
        out->write("OK target selected\r\n");
        print_ap_pretty(out, index - 1);
        return;
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "set")) {
        uint8_t mac[6];
        uint32_t channel = 0;
        if (!mac_parse(argv[2], mac)) { out->write("error: invalid unicast BSSID\r\n"); return; }
        if (argc == 4) {
            if (!number(argv[3], 14, &channel) || channel == 0) { out->write("error: channel must be 1..14\r\n"); return; }
        } else {
            for (unsigned i = 0; i < ap_count; ++i) if (!memcmp(mac, aps[i].bssid, 6)) channel = aps[i].channel;
        }
        if (!channel) { out->write("error: scan first or specify the channel\r\n"); return; }
        memcpy(target, mac, 6); target_channel = (uint8_t)channel; target_valid = true;
        memset(&clients, 0, sizeof(clients));
        out->write("OK target selected\r\n"); return;
    }
    out->write("error: usage: target select <scan-id> | set <bssid> [channel] | show | clear\r\n");
}
void wifi_service_suggest(const console_output_t *out) {
    // Read state only: printing a suggestion must never advance a job or a chunk.
    if (scanning) {
        out->write("Next: status - check scan progress\r\n"
                   "Next: stop - cancel the current scan\r\n");
        return;
    }
    if (observing) {
        out->write("Next: clients status - check discovery progress\r\n"
                   "Next: clients list - inspect observations so far\r\n"
                   "Next: clients stop - stop discovery and keep observations\r\n");
        return;
    }
    uint8_t macs[WIFI_CLIENT_MAX][6];
    radio_lock();
    unsigned count = target_valid && clients.channel == target_channel && !memcmp(clients.bssid, target, 6)
                   ? clients.count : 0;
    for (unsigned i = 0; i < count; ++i) memcpy(macs[i], clients.rows[i].mac, 6);
    bool active = capture.active;
    bool header_done = capture.header_done;
    bool pending = capture.pending_length != 0;
    bool drained = capture_drained(&capture);
    uint32_t sequence = capture.sequence;
    uint64_t deadline = capture.deadline_us;
    bool pmf_required = capture.pmf == PMF_REQUIRED && !memcmp(capture.bssid, target, 6);
    radio_unlock();
    if (capture_owner) {
        if (capture_owner == out && !terminal_stream) {
            if (drained) reply(out, "Next: capture close %" PRIu32 " - release the fully drained capture\r\n", session);
            else if (pending) reply(out, "Next: capture ack %" PRIu32 " %" PRIu32 " - ACK the last DATA only after checking its CRC and saving it\r\n", session, sequence);
            else reply(out, "Next: capture read %" PRIu32 " %" PRIu32 " - read the current chunk\r\n", session, sequence);
        }
        out->write("Next: capture status - inspect the current capture\r\n");
        if (active) out->write("Next: capture stop - stop reception and retain pending data\r\n");
        if (deauth.active) out->write("Next: deauth stop - cancel the remaining request calls\r\n");
        if (deauth.request_id) out->write("Next: deauth status - inspect the existing request\r\n");
        if (capture_owner == out && active && header_done && radio_now_us() < deadline &&
            !pmf_required && !deauth.request_id && radio_deauth_supported()) {
            for (unsigned i = 0; i < count; ++i) {
                char mac[18]; mac_text(mac, macs[i]);
                if (terminal_stream) reply(out, "Next: deauth once %u - one request to client %s\r\n", i + 1, mac);
                else reply(out, "Next: deauth once %" PRIu32 " %u 1 - one request to client %s\r\n", session, i + 1, mac);
            }
        }
        return;
    }
    if (!target_valid) {
        for (unsigned i = 0; i < ap_count; ++i) {
            char mac[18]; mac_text(mac, aps[i].bssid);
            reply(out, "Next: target select %u - select AP %s on channel %u\r\n", i + 1, mac, aps[i].channel);
        }
        out->write("Next: scan - scan for access points\r\n"
                   "Next: help - list command syntax\r\n");
        return;
    }
    out->write("Next: clients watch 30 - observe clients and print results automatically; replaces the list\r\n"
               "Next: clients start 30 - observe in background; replaces the list\r\n");
    if (count) out->write("Next: clients list - review saved client numbers and MAC addresses\r\n");
    if (session != UINT32_MAX) {
        out->write("Next: capture stream 60 - passive capture; enable PuTTY logging first\r\n");
        if (!pmf_required && radio_deauth_supported()) {
            for (unsigned i = 0; i < count; ++i) {
                char mac[18]; mac_text(mac, macs[i]);
                reply(out, "Next: capture stream 60 deauth %u - capture and one request to %s; enable logging first\r\n", i + 1, mac);
            }
        }
    } else out->write("Next: reset - reboot to renew exhausted capture IDs\r\n");
    out->write("Next: audit - review the selected AP configuration\r\n");
}
static void clients_command(int argc, const char *const *argv, const console_output_t *out) {
    if (argc == 2 && (!strcmp(argv[1], "status") || !strcmp(argv[1], "list"))) {
        radio_lock();
        uint64_t now = radio_now_us();
        wifi_clients_tick(&clients, now);
        wifi_clients_t snapshot = clients;
        radio_unlock();
        char ap[18]; mac_text(ap, snapshot.bssid);
        reply(out, "CLIENTS active=%u count=%u limit=%u overflow=%" PRIu32 " reason=%s bssid=%s channel=%u\r\n",
              snapshot.active ? 1u : 0u, snapshot.count, WIFI_CLIENT_MAX, snapshot.overflow,
              snapshot.reason ? snapshot.reason : "none", ap, snapshot.channel);
        if (!strcmp(argv[1], "status")) return;
        for (unsigned i = 0; i < snapshot.count; ++i) {
            const wifi_client_t *row = &snapshot.rows[i];
            char mac[18], signal[16]; mac_text(mac, row->mac);
            if (row->have_rssi) (void)snprintf(signal, sizeof(signal), "%d", row->rssi);
            else (void)snprintf(signal, sizeof(signal), "unknown");
            uint64_t age = now >= row->last_us ? (now - row->last_us) / 1000 : 0;
            reply(out, "CLIENT %u mac=%s rssi=%s tx=%" PRIu32 " rx=%" PRIu32
                  " age_ms=%" PRIu64 " evidence=data\r\n", i + 1, mac, signal, row->tx, row->rx, age);
        }
        out->write("OK clients\r\n"); return;
    }
    if (argc == 2 && !strcmp(argv[1], "stop")) {
        if (observing) finish_clients("stopped", out);
        out->write("OK clients stopped\r\n"); return;
    }
    if (argc == 2 && !strcmp(argv[1], "clear")) {
        if (busy()) { out->write("error: busy; finish the current job first\r\n"); return; }
        memset(&clients, 0, sizeof(clients));
        out->write("OK clients cleared\r\n"); return;
    }
    if ((argc == 2 || argc == 3) && (!strcmp(argv[1], "start") || !strcmp(argv[1], "watch"))) {
        uint32_t seconds = 30;
        if (argc == 3 && (!number(argv[2], 600, &seconds) || !seconds)) {
            out->write("error: seconds must be 1..600\r\n"); return;
        }
        if (busy()) { out->write("error: busy; finish the current job first\r\n"); return; }
        if (!target_valid) { out->write("error: select a target first\r\n"); return; }
        wifi_clients_begin(&clients, target, target_channel, radio_now_us(), seconds);
        int error = radio_capture_start(target_channel, receive_clients);
        if (error) {
            radio_lock(); wifi_clients_finish(&clients, "start_error"); radio_unlock();
            reply(out, "error: radio start %d\r\n", error); return;
        }
        observing = true; clients_owner = out;
        clients_watch = !strcmp(argv[1], "watch");
        reply(out, "OK clients started seconds=%" PRIu32 "\r\n", seconds); return;
    }
    out->write("error: usage: clients start|watch [seconds:1..600] | status | list | stop | clear\r\n");
}
static void stream_poll(void) {
    if (!terminal_stream || !capture_owner) return;
    // Send at most one chunk per application poll, leaving input/stop responsive.
    uint8_t bytes[CAPTURE_CHUNK_MAX];
    radio_lock();
    size_t length = capture_peek(&capture, bytes);
    bool done = capture_drained(&capture);
    uint32_t sequence = capture.sequence;
    capture_stats_t stats = capture.stats;
    const char *reason = capture.reason;
    radio_unlock();
    if (length) {
        char hex[CAPTURE_CHUNK_MAX * 2 + 1];
        for (size_t i = 0; i < length; ++i) (void)snprintf(hex + i * 2, 3, "%02x", bytes[i]);
        reply(capture_owner, "PCAP DATA %" PRIu32 " %" PRIu32 " %u %08" PRIx32 " %s\r\n",
              session, sequence, (unsigned)length, capture_crc32(bytes, length), hex);
        // Terminal mode has no host ACK. The offline exporter must validate all
        // sequences, CRCs, counts and the end marker before accepting a PCAP.
        radio_lock(); (void)capture_ack(&capture, sequence); radio_unlock();
    } else if (done) {
        if (receiving) { radio_capture_stop(); receiving = false; }
        deauth_cancel(&deauth, "closed");
        reply(capture_owner, "PCAP END id=%" PRIu32 " sequence=%" PRIu32 " records=%" PRIu32
              " bytes=%" PRIu32 " dropped=%" PRIu32 " reason=%s\r\n",
              session, sequence, stats.retained, stats.bytes + 24, stats.dropped, reason);
        capture_status(capture_owner);
        if (deauth.request_id) deauth_status(capture_owner);
        const console_output_t *owner = capture_owner;
        terminal_stream = false; capture_owner = NULL;
        wifi_service_suggest(owner);
    }
}
static void capture_command(int argc, const char *const *argv, const console_output_t *out) {
    if (argc == 2 && !strcmp(argv[1], "status")) { capture_status(out); return; }
    if (argc >= 2 && (!strcmp(argv[1], "start") || !strcmp(argv[1], "stream"))) {
        uint32_t seconds = 60, epoch = 0;
        bool request = !strcmp(argv[1], "stream") && argc >= 4 && !strcmp(argv[3], "deauth");
        uint8_t client[6];
        if ((request ? (argc < 5 || argc > 6) : argc > 4) ||
            (argc >= 3 && (!number(argv[2], 600, &seconds) || !seconds)) ||
            (!request && argc == 4 && !number(argv[3], 4102444800u, &epoch)) ||
            (request && argc == 6 && !number(argv[5], 4102444800u, &epoch))) {
            out->write("error: usage: capture start|stream [seconds:1..600] [unix_seconds]; "
                       "or capture stream <seconds> deauth <client> [unix_seconds]\r\n"); return;
        }
        if (busy()) { out->write("error: busy; finish the current job first\r\n"); return; }
        if (!target_valid) { out->write("error: select a target first\r\n"); return; }
        // Validate the entire combined command before starting reception or consuming a session ID.
        if (request && !client_resolve(argv[4], client)) {
            out->write("error: invalid client; use a unicast MAC different from the AP or an ID from clients list for this target\r\n"); return;
        }
        if (request && !radio_deauth_supported()) {
            out->write("UNSUPPORTED deauth: build the wifi profile\r\n"); return;
        }
        if (session == UINT32_MAX) { out->write("error: session IDs exhausted; reset required\r\n"); return; }
        if (receiving) { radio_capture_stop(); receiving = false; } // Quiesce an expired callback before resetting its queue.
        deauth_clear(&deauth); deauth_eapol_start = 0;
        capture_begin(&capture, target, target_channel, radio_now_us(), seconds, epoch);
        int error = radio_capture_start(target_channel, receive);
        if (error) { capture_finish(&capture, "start_error"); reply(out, "error: radio start %d\r\n", error); return; }
        ++session;
        receiving = true; capture_owner = out;
        terminal_stream = !strcmp(argv[1], "stream");
        reply(out, "OK capture id=%" PRIu32 " seconds=%" PRIu32 " epoch=%" PRIu32 " limit=%u format=pcap-radiotap\r\n",
              session, seconds, epoch, CAPTURE_BYTE_LIMIT);
        if (terminal_stream) {
            char mac[18]; mac_text(mac, target);
            reply(out, "PCAP BEGIN id=%" PRIu32 " bssid=%s channel=%u epoch=%" PRIu32 "\r\n",
                  session, mac, target_channel, epoch);
        }
        if (request) {
            // Emit and advance only the global header before using the ordinary request path.
            // Scheduling does not transmit here; the next application poll checks capture/PMF first.
            stream_poll();
            char resolved[18]; mac_text(resolved, client); // Freeze the chosen MAC before scheduling.
            const char *args[] = {"deauth", "once", resolved};
            deauth_command(3, args, out);
        }
        return;
    }
    if (argc == 2 && !strcmp(argv[1], "stop")) {
        if (capture_owner) finish_capture("stopped");
        out->write("OK capture stopped; pending data retained\r\n"); return;
    }
    if (argc == 2 && !strcmp(argv[1], "discard")) {
        if (capture_owner && capture_owner != out) { out->write("error: capture belongs to another console\r\n"); return; }
        finish_capture("discarded"); capture_owner = NULL;
        terminal_stream = false;
        out->write("OK capture discarded\r\n"); return;
    }
    uint32_t id, sequence;
    if (terminal_stream && argc >= 2 && (!strcmp(argv[1], "read") || !strcmp(argv[1], "ack") || !strcmp(argv[1], "close"))) {
        out->write("error: terminal stream drains automatically; use capture stop or discard\r\n"); return;
    }
    if (argc == 3 && !strcmp(argv[1], "close") && number(argv[2], UINT32_MAX, &id) && id == session && session) {
        if (!capture_owner) { out->write("OK capture closed\r\n"); return; }
        if (capture_owner != out) { out->write("error: capture belongs to another console\r\n"); return; }
        radio_lock(); bool drained = capture_drained(&capture); radio_unlock();
        if (!drained) { out->write("error: capture has unread data or is active\r\n"); return; }
        // A receive callback may have expired the capture before the next service poll.
        if (receiving) { radio_capture_stop(); receiving = false; }
        deauth_cancel(&deauth, "closed");
        capture_owner = NULL; out->write("OK capture closed\r\n"); return;
    }
    if (argc == 4 && (!strcmp(argv[1], "read") || !strcmp(argv[1], "ack")) &&
        number(argv[2], UINT32_MAX, &id) && number(argv[3], UINT32_MAX, &sequence)) {
        if (id != session || capture_owner != out) { out->write("error: capture session or owner mismatch\r\n"); return; }
        if (!strcmp(argv[1], "ack")) {
            radio_lock(); bool accepted = capture_ack(&capture, sequence); radio_unlock();
            if (accepted) reply(out, "ACK %" PRIu32 " %" PRIu32 "\r\n", id, sequence);
            else out->write("error: unexpected sequence\r\n");
            return;
        }
        uint8_t bytes[CAPTURE_CHUNK_MAX];
        radio_lock();
        bool expected = sequence == capture.sequence;
        size_t length = expected ? capture_peek(&capture, bytes) : 0;
        bool done = capture_drained(&capture);
        radio_unlock();
        if (!expected) { out->write("error: unexpected sequence\r\n"); return; }
        if (!length) { reply(out, "%s %" PRIu32 " %" PRIu32 "\r\n", done ? "END" : "WAIT", id, sequence); return; }
        char hex[CAPTURE_CHUNK_MAX * 2 + 1];
        for (size_t i = 0; i < length; ++i) (void)snprintf(hex + i * 2, 3, "%02x", bytes[i]);
        reply(out, "DATA %" PRIu32 " %" PRIu32 " %u %08" PRIx32 " %s\r\n",
              id, sequence, (unsigned)length, capture_crc32(bytes, length), hex);
        return;
    }
    out->write("error: usage: capture start|stream|status|stop|read|ack|close|discard; see help capture\r\n");
}
static void deauth_status(const console_output_t *out) {
    radio_lock();
    capture_tick(&capture, radio_now_us());
    bool active = capture.active;
    uint32_t eapol = capture.stats.eapol;
    wifi_pmf_t pmf = capture.pmf;
    radio_unlock();
    if (!active) deauth_cancel(&deauth, "capture_ended");
    if (pmf == PMF_REQUIRED) deauth_cancel(&deauth, "pmf_required");
    char client[18]; mac_text(client, deauth.client);
    reply(out, "DEAUTH supported=%u capture=%" PRIu32 " request=%" PRIu32
          " state=%s reason=%s client=%s attempted=%u accepted=%u error=%d limit=%u"
          " eapol_observed=%" PRIu32 " pmf_ap=%s delivery=unverified\r\n",
          radio_deauth_supported() ? 1u : 0u, deauth.capture_id, deauth.request_id,
          deauth.state ? deauth.state : "idle", deauth.reason ? deauth.reason : "none", client,
          deauth.attempted, deauth.accepted, deauth.error, DEAUTH_FRAME_LIMIT,
          deauth.request_id && eapol >= deauth_eapol_start ? eapol - deauth_eapol_start : 0,
          wifi_pmf_name(pmf));
}
static void deauth_command(int argc, const char *const *argv, const console_output_t *out) {
    if (argc == 3 && !strcmp(argv[1], "once")) {
        if (!terminal_stream || capture_owner != out) {
            out->write("error: start your terminal capture stream first\r\n"); return;
        }
        char id[11]; (void)snprintf(id, sizeof(id), "%" PRIu32, session);
        const char *args[] = {"deauth", "once", id, argv[2], "1"};
        deauth_command(5, args, out); // Same identity on every retry; original checks and limits apply.
        return;
    }
    if (argc == 2 && !strcmp(argv[1], "status")) { deauth_status(out); return; }
    if (argc == 2 && !strcmp(argv[1], "stop")) {
        deauth_cancel(&deauth, "stopped"); deauth_status(out); return;
    }
    uint32_t id, request;
    uint8_t client[6];
    if (argc != 5 || strcmp(argv[1], "once") || !number(argv[2], UINT32_MAX, &id) ||
        !number(argv[4], UINT32_MAX, &request) || !request) {
        out->write("error: usage: deauth status | stop | once <capture-id> <client> <request-id>\r\n"); return;
    }
    if (!client_resolve(argv[3], client)) {
        out->write("error: invalid client; use a unicast MAC different from the AP or an ID from clients list for this target\r\n"); return;
    }
    if (!radio_deauth_supported()) { out->write("UNSUPPORTED deauth: build the wifi profile\r\n"); return; }
    if (!id || id != session || capture_owner != out) {
        out->write("error: capture session or owner mismatch\r\n"); return;
    }
    radio_lock();
    capture_tick(&capture, radio_now_us());
    bool active = capture.active, draining = capture.header_done;
    wifi_pmf_t pmf = capture.pmf;
    uint64_t deadline = capture.deadline_us;
    uint32_t eapol = capture.stats.eapol;
    radio_unlock();
    // Completed/cancelled requests remain replayable, but never send another burst.
    if (!deauth.request_id && (!active || !draining || pmf == PMF_REQUIRED)) {
        out->write("error: active capture with header acknowledged and PMF not required is needed\r\n"); return;
    }
    deauth_result_t result = deauth_begin(&deauth, id, request, target, client, target_channel, radio_now_us(), deadline);
    if (result == DEAUTH_NEW) deauth_eapol_start = eapol;
    if (result == DEAUTH_NEW || result == DEAUTH_DUPLICATE) { deauth_status(out); return; }
    out->write(result == DEAUTH_USED ? "error: only one deauth request per capture\r\n" :
               result == DEAUTH_CONFLICT ? "error: request ID conflicts with original client\r\n" :
               "error: invalid deauth target or expired capture\r\n");
}
void wifi_service_command(int argc, const char *const *argv, const console_output_t *out) {
    if (!strcmp(argv[0], "scan")) {
        if (argc > 2 || (argc == 2 && strcmp(argv[1], "passive") && strcmp(argv[1], "active"))) {
            out->write("error: usage: scan [passive|active]\r\n"); return;
        }
        const char *args[] = {"wifi", "scan", argc == 2 ? argv[1] : "passive"};
        bool was_busy = busy();
        wifi_service_command(3, args, out);
        if (!was_busy && scanning && scan_owner == out) scan_pretty = true;
        return;
    }
    if (!strcmp(argv[0], "target")) { target_command(argc, argv, out); return; }
    if (!strcmp(argv[0], "capture")) { capture_command(argc, argv, out); return; }
    if (!strcmp(argv[0], "clients")) { clients_command(argc, argv, out); return; }
    if (!strcmp(argv[0], "deauth")) { deauth_command(argc, argv, out); return; }
    if (!strcmp(argv[0], "status") && argc == 1) {
        reply(out, "STATUS radio=%s aps=%u target=%u deauth=%s storage=stream-only\r\n",
              scanning ? "scanning" : observing ? "discovering" : receiving ? "capturing" : capture_owner ? "draining" : "idle", ap_count, target_valid ? 1u : 0u,
              radio_deauth_supported() ? "available" : "unsupported");
        return;
    }
    if (!strcmp(argv[0], "stop") && argc == 1) {
        deauth_cancel(&deauth, "stopped");
        if (observing) finish_clients("stopped", out);
        if (scanning) { radio_scan_cancel(); scan_cancelled = true; }
        if (capture_owner) finish_capture("stopped");
        out->write("OK stop requested\r\n"); return;
    }
    if (!strcmp(argv[0], "audit") && argc == 1) {
        if (!target_valid) { out->write("error: select a target first\r\n"); return; }
        for (unsigned i = 0; i < ap_count; ++i) if (!memcmp(target, aps[i].bssid, 6)) {
            print_ap(out, i);
            reply(out, "AUDIT configuration=%s pmf=unknown password_strength=untested exchange_validation=external\r\n",
                  aps[i].auth == 0 ? "open" : aps[i].auth <= 2 || aps[i].auth == 4 ? "legacy_security" : "no_legacy_flag");
            return;
        }
        out->write("AUDIT configuration=unknown; scan required; capture alone does not prove a vulnerability\r\n"); return;
    }
    if (!strcmp(argv[0], "wifi") && argc >= 2) {
        if (!strcmp(argv[1], "scan") && (argc == 2 || (argc == 3 && (!strcmp(argv[2], "passive") || !strcmp(argv[2], "active"))))) {
            if (busy()) { out->write("error: busy; finish the current job first\r\n"); return; }
            int error = radio_scan_start(argc == 2 || !strcmp(argv[2], "passive"));
            if (error) { reply(out, "error: scan start %d\r\n", error); return; }
            scanning = true; scan_cancelled = false; scan_owner = out;
            scan_progress_reported = false;
            scan_pretty = false;
            ap_count = ap_total = 0;
            out->write("OK scan started\r\n"); return;
        }
        if (!strcmp(argv[1], "aps") && argc == 2) {
            reply(out, "APS count=%u total=%u scanning=%u\r\n", ap_count, ap_total, scanning ? 1u : 0u);
            for (unsigned i = 0; i < ap_count; ++i) print_ap(out, i);
            out->write("OK aps\r\n"); return;
        }
        uint32_t id;
        if (!strcmp(argv[1], "ap") && argc == 3 && number(argv[2], ap_count, &id) && id) {
            print_ap(out, id - 1); out->write("OK ap\r\n"); return;
        }
    }
    out->write("error: invalid arguments; use help\r\n");
}
