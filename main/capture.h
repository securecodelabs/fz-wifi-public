#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "wifi_frames.h"
#define CAPTURE_SLOTS 16
#define CAPTURE_FRAME_MAX 2304
#define CAPTURE_RECORD_MAX (16 + 15 + CAPTURE_FRAME_MAX)
#define CAPTURE_CHUNK_MAX 256
#define CAPTURE_BYTE_LIMIT (1024u * 1024u)
// All methods are serialized by the radio adapter's short critical section.
typedef struct {
    uint32_t seen, filtered, invalid, dropped, retained, bytes, eapol, messages[4];
} capture_stats_t;
typedef struct {
    uint16_t length;
    uint8_t bytes[CAPTURE_RECORD_MAX];
} capture_record_t;
typedef struct {
    bool active, header_done;
    uint8_t bssid[6], channel;
    uint64_t start_us, deadline_us, context_us[2];
    bool have_context[2];
    uint32_t epoch, sequence;
    unsigned head, count, offset;
    capture_stats_t stats;
    wifi_pmf_t pmf; // Strongest AP advertisement this session; not negotiated protection.
    capture_record_t records[CAPTURE_SLOTS];
    uint8_t pending[CAPTURE_CHUNK_MAX];
    size_t pending_length;
    const char *reason;
} capture_t;
void capture_begin(capture_t *capture, const uint8_t bssid[6], uint8_t channel,
                   uint64_t now_us, uint32_t seconds, uint32_t epoch);
void capture_ingest(capture_t *capture, const uint8_t *frame, size_t length,
                    uint8_t channel, int8_t rssi, uint64_t now_us);
void capture_tick(capture_t *capture, uint64_t now_us);
void capture_finish(capture_t *capture, const char *reason);
// Repeated peek calls return identical bytes until ACK; reads never discard data.
size_t capture_peek(capture_t *capture, uint8_t *bytes);
bool capture_ack(capture_t *capture, uint32_t sequence);
bool capture_drained(const capture_t *capture);
uint32_t capture_crc32(const uint8_t *bytes, size_t length);
