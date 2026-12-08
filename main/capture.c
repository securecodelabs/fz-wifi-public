#include "capture.h"
#include "wifi_frames.h"
#include <string.h>

static void put16(uint8_t *p, uint16_t value) { p[0] = (uint8_t)value; p[1] = (uint8_t)(value >> 8); }
static void put32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (8 * i));
}
void capture_begin(capture_t *c, const uint8_t bssid[6], uint8_t channel,
                   uint64_t now, uint32_t seconds, uint32_t epoch) {
    memset(c, 0, sizeof(*c));
    memcpy(c->bssid, bssid, 6);
    c->channel = channel;
    c->start_us = now;
    c->deadline_us = now + (uint64_t)seconds * 1000000;
    c->epoch = epoch;
    c->active = true;
    c->reason = "running";
}
void capture_finish(capture_t *c, const char *reason) { c->active = false; c->reason = reason; }
void capture_tick(capture_t *c, uint64_t now) {
    if (c->active && now >= c->deadline_us) capture_finish(c, "timeout");
}
void capture_ingest(capture_t *c, const uint8_t *frame, size_t n,
                    uint8_t channel, int8_t rssi, uint64_t now) {
    capture_tick(c, now);
    if (!c->active) return;
    ++c->stats.seen;
    if (channel != c->channel) { ++c->stats.filtered; return; }
    if (n > CAPTURE_FRAME_MAX) { ++c->stats.invalid; return; }
    frame_info_t info = wifi_frame_inspect(frame, n, c->bssid);
    if (info.kind == FRAME_INVALID) { ++c->stats.invalid; return; }
    if (info.kind == FRAME_IGNORE) { ++c->stats.filtered; return; }
    if (info.kind == FRAME_CONTEXT) {
        wifi_pmf_t observed = wifi_frame_pmf(frame, n, c->bssid);
        // Retain the strongest advertisement for this capture. An unreadable or
        // weaker later beacon must not erase required-PMF evidence between polls.
        if (observed > c->pmf) c->pmf = observed;
    }
    unsigned context = n && (frame[0] >> 4) == 5 ? 1 : 0; // Keep probe-response context independently of beacons.
    if (info.kind == FRAME_CONTEXT && c->have_context[context] && now - c->context_us[context] < 5000000) {
        ++c->stats.filtered;
        return;
    }
    if (info.kind == FRAME_EAPOL) {
        ++c->stats.eapol;
        if (info.message) ++c->stats.messages[info.message - 1];
    }
    size_t length = 16 + 15 + n;
    if (c->stats.bytes + length > CAPTURE_BYTE_LIMIT) { capture_finish(c, "byte_limit"); return; }
    if (c->count == CAPTURE_SLOTS) { ++c->stats.dropped; return; }
    capture_record_t *record = &c->records[(c->head + c->count) % CAPTURE_SLOTS];
    record->length = (uint16_t)length;
    uint64_t elapsed = now >= c->start_us ? now - c->start_us : 0;
    put32(record->bytes, c->epoch + (uint32_t)(elapsed / 1000000));
    put32(record->bytes + 4, (uint32_t)(elapsed % 1000000));
    put32(record->bytes + 8, (uint32_t)(15 + n));
    put32(record->bytes + 12, (uint32_t)(15 + n));
    // Radiotap: flags (no FCS), channel/frequency, and signed antenna signal.
    uint8_t *rt = record->bytes + 16;
    memset(rt, 0, 15);
    put16(rt + 2, 15);
    put32(rt + 4, 0x2a);
    put16(rt + 10, channel == 14 ? 2484 : (uint16_t)(2407 + 5 * channel));
    put16(rt + 12, 0x0080); // 2 GHz band; modulation is deliberately unspecified.
    rt[14] = (uint8_t)rssi;
    memcpy(rt + 15, frame, n);
    ++c->count;
    ++c->stats.retained;
    c->stats.bytes += (uint32_t)length;
    if (info.kind == FRAME_CONTEXT) { c->have_context[context] = true; c->context_us[context] = now; }
}
size_t capture_peek(capture_t *c, uint8_t *bytes) {
    if (!c->pending_length) {
        if (!c->header_done) {
            memset(c->pending, 0, 24);
            put32(c->pending, 0xa1b2c3d4);
            put16(c->pending + 4, 2);
            put16(c->pending + 6, 4);
            put32(c->pending + 16, CAPTURE_FRAME_MAX + 15);
            put32(c->pending + 20, 127); // LINKTYPE_IEEE802_11_RADIOTAP.
            c->pending_length = 24;
        } else if (c->count) {
            const capture_record_t *record = &c->records[c->head];
            size_t remaining = record->length - c->offset;
            c->pending_length = remaining > CAPTURE_CHUNK_MAX ? CAPTURE_CHUNK_MAX : remaining;
            memcpy(c->pending, record->bytes + c->offset, c->pending_length);
        }
    }
    memcpy(bytes, c->pending, c->pending_length);
    return c->pending_length;
}
bool capture_ack(capture_t *c, uint32_t sequence) {
    if (c->sequence && sequence == c->sequence - 1) return true; // Lost ACK replies are retryable.
    if (sequence != c->sequence || !c->pending_length) return false;
    if (!c->header_done) c->header_done = true;
    else {
        c->offset += (unsigned)c->pending_length;
        if (c->offset == c->records[c->head].length) {
            c->offset = 0;
            c->head = (c->head + 1) % CAPTURE_SLOTS;
            --c->count;
        }
    }
    c->pending_length = 0;
    ++c->sequence;
    return true;
}
bool capture_drained(const capture_t *c) {
    return !c->active && c->header_done && !c->count && !c->pending_length;
}
uint32_t capture_crc32(const uint8_t *bytes, size_t length) {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
