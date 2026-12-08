#include "deauth.h"
#include "wifi_radio.h"
#include <string.h>

static bool unicast(const uint8_t mac[6]) {
    unsigned bits = 0;
    for (unsigned i = 0; i < 6; ++i) bits |= mac[i];
    return bits && !(mac[0] & 1);
}
void deauth_frame_make(uint8_t frame[DEAUTH_FRAME_SIZE], const uint8_t bssid[6],
                       const uint8_t client[6], bool from_ap) {
    memset(frame, 0, DEAUTH_FRAME_SIZE);
    frame[0] = 0xc0; // Management/deauthentication; unprotected, no DS flags.
    memcpy(frame + 4, from_ap ? client : bssid, 6);
    memcpy(frame + 10, from_ap ? bssid : client, 6);
    memcpy(frame + 16, bssid, 6); // BSSID stays the AP in both directions.
    frame[24] = 7; // Class 3 frame received from a nonassociated station.
}
bool deauth_frame_valid(const uint8_t *p, size_t n) {
    if (!p || n != DEAUTH_FRAME_SIZE || p[0] != 0xc0 || p[1] || p[2] || p[3] ||
        p[22] || p[23] || p[24] != 7 || p[25]) return false;
    if (!unicast(p + 4) || !unicast(p + 10) || !unicast(p + 16) || !memcmp(p + 4, p + 10, 6)) return false;
    return !memcmp(p + 4, p + 16, 6) || !memcmp(p + 10, p + 16, 6);
}
void deauth_clear(deauth_job_t *job) {
    memset(job, 0, sizeof(*job));
    job->state = "idle"; job->reason = "none";
}
deauth_result_t deauth_begin(deauth_job_t *j, uint32_t capture_id, uint32_t request_id,
                             const uint8_t bssid[6], const uint8_t client[6], uint8_t channel,
                             uint64_t now, uint64_t capture_deadline) {
    if (!capture_id || !request_id || !unicast(bssid) || !unicast(client) ||
        !memcmp(bssid, client, 6) || channel < 1 || channel > 14) return DEAUTH_INVALID;
    if (j->request_id) {
        if (j->capture_id != capture_id || j->request_id != request_id) return DEAUTH_USED;
        return j->channel == channel && !memcmp(j->bssid, bssid, 6) && !memcmp(j->client, client, 6)
            ? DEAUTH_DUPLICATE : DEAUTH_CONFLICT;
    }
    if (now >= capture_deadline || now > UINT64_MAX - DEAUTH_TIMEOUT_US) return DEAUTH_INVALID;
    deauth_clear(j);
    j->capture_id = capture_id; j->request_id = request_id; j->channel = channel;
    memcpy(j->bssid, bssid, 6); memcpy(j->client, client, 6);
    j->next_us = now;
    j->deadline_us = now + DEAUTH_TIMEOUT_US;
    if (j->deadline_us > capture_deadline) j->deadline_us = capture_deadline;
    j->active = true; j->state = "running"; j->reason = "scheduled";
    return DEAUTH_NEW;
}
void deauth_cancel(deauth_job_t *j, const char *reason) {
    if (!j->active) return;
    j->active = false; j->state = "cancelled"; j->reason = reason;
}
void deauth_poll(deauth_job_t *j, uint64_t now) {
    if (!j->active) return;
    if (now >= j->deadline_us) { deauth_cancel(j, "deadline"); return; }
    if (now < j->next_us) return;
    uint8_t frame[DEAUTH_FRAME_SIZE];
    deauth_frame_make(frame, j->bssid, j->client, (j->attempted % 2) == 0);
    ++j->attempted;
    j->error = radio_deauth_send(frame, sizeof(frame), j->channel);
    if (j->error) { j->active = false; j->state = "error"; j->reason = "driver"; return; }
    ++j->accepted;
    if (j->attempted == DEAUTH_FRAME_LIMIT) {
        j->active = false; j->state = "complete"; j->reason = "limit";
        return;
    }
    // Space from driver completion, not the earlier poll timestamp: a slow TX
    // call must not make another frame immediately eligible when it returns.
    uint64_t finished = radio_now_us();
    if (finished < now) finished = now;
    if (finished >= j->deadline_us) { deauth_cancel(j, "deadline"); return; }
    j->next_us = j->deadline_us - finished < DEAUTH_INTERVAL_US
        ? j->deadline_us : finished + DEAUTH_INTERVAL_US;
}
