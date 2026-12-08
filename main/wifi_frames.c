#include "wifi_frames.h"
#include <stdbool.h>
#include <string.h>

const char *wifi_pmf_name(wifi_pmf_t pmf) {
    switch (pmf) {
        case PMF_DISABLED: return "disabled";
        case PMF_CAPABLE: return "capable";
        case PMF_REQUIRED: return "required";
        default: return "unknown";
    }
}
static unsigned le16(const uint8_t *p) { return p[0] | ((unsigned)p[1] << 8); }
static wifi_pmf_t rsn_pmf(const uint8_t *p, size_t n) {
    if (n < 8 || le16(p) != 1) return PMF_UNKNOWN;
    size_t offset = 6;
    // Skip the bounded pairwise-cipher and AKM suite lists.
    for (unsigned i = 0; i < 2; ++i) {
        if (n - offset < 2) return PMF_UNKNOWN;
        unsigned count = le16(p + offset); offset += 2;
        if (!count || count > (n - offset) / 4) return PMF_UNKNOWN;
        offset += count * 4;
    }
    if (offset == n) return PMF_DISABLED; // Omitted capabilities have a zero default.
    if (n - offset < 2) return PMF_UNKNOWN;
    unsigned caps = le16(p + offset); offset += 2;
    if (offset != n) { // Optional PMKID list and group-management cipher.
        if (n - offset < 2) return PMF_UNKNOWN;
        unsigned count = le16(p + offset); offset += 2;
        if (count > (n - offset) / 16) return PMF_UNKNOWN;
        offset += count * 16;
        if (n - offset != 0 && n - offset != 4) return PMF_UNKNOWN;
    }
    if ((caps & 0x40) && !(caps & 0x80)) return PMF_UNKNOWN;
    return (caps & 0x40) ? PMF_REQUIRED : (caps & 0x80) ? PMF_CAPABLE : PMF_DISABLED;
}
wifi_pmf_t wifi_frame_pmf(const uint8_t *p, size_t n, const uint8_t bssid[6]) {
    if (wifi_frame_inspect(p, n, bssid).kind != FRAME_CONTEXT || memcmp(p + 10, bssid, 6)) return PMF_UNKNOWN;
    wifi_pmf_t result = PMF_UNKNOWN;
    bool found = false;
    for (size_t offset = 36; offset < n; offset += (size_t)p[offset + 1] + 2) {
        if (p[offset] != 48) continue;
        if (found) return PMF_UNKNOWN; // Ambiguous duplicate RSN element.
        result = rsn_pmf(p + offset + 2, p[offset + 1]); found = true;
    }
    return result;
}

static bool valid_ies(const uint8_t *p, size_t length) {
    while (length) {
        if (length < 2 || p[1] > length - 2 || (p[0] == 0 && p[1] > 32)) return false;
        size_t size = (size_t)p[1] + 2;
        p += size;
        length -= size;
    }
    return true;
}

frame_info_t wifi_frame_inspect(const uint8_t *p, size_t n, const uint8_t bssid[6]) {
    frame_info_t result = {FRAME_IGNORE, 0};
    if (n < 24) return (frame_info_t){FRAME_INVALID, 0};
    const unsigned fc = p[0] | ((unsigned)p[1] << 8);
    const unsigned type = (fc >> 2) & 3, subtype = (fc >> 4) & 15;
    if ((fc & 3) != 0) return (frame_info_t){FRAME_INVALID, 0};
    // Fragmented or encrypted payloads cannot be parsed as a complete cleartext exchange.
    if ((fc & 0x4400) || (p[22] & 15)) return result;
    if (type == 0) {
        if ((fc & 0x300) || memcmp(p + 16, bssid, 6)) return result;
        size_t fixed;
        switch (subtype) {
            case 8: case 5: fixed = 36; result.kind = FRAME_CONTEXT; break;
            case 0: fixed = 28; result.kind = FRAME_AUTH; break;
            case 2: fixed = 34; result.kind = FRAME_AUTH; break;
            case 1: case 3: fixed = 30; result.kind = FRAME_AUTH; break;
            case 11: return (frame_info_t){n >= 30 ? FRAME_AUTH : FRAME_INVALID, 0}; // SAE/shared-key bodies are opaque here.
            case 10: case 12:
                return (frame_info_t){n >= 26 ? FRAME_AUTH : FRAME_INVALID, 0};
            default: return result;
        }
        if (n < fixed || !valid_ies(p + fixed, n - fixed)) result.kind = FRAME_INVALID;
        return result;
    }
    if (type != 2 || (subtype & 4)) return result; // No payload in null-data subtypes.
    unsigned direction = (fc >> 8) & 3;
    if (direction == 3) return result; // Four-address WDS is outside this capture profile.
    size_t ap_offset = direction == 1 ? 4 : direction == 2 ? 10 : 16;
    if (memcmp(p + ap_offset, bssid, 6)) return result;
    size_t header = 24;
    if (subtype & 8) {
        if (n < 26) return (frame_info_t){FRAME_INVALID, 0};
        if (p[24] & 0x80) return result; // A-MSDU needs subframe parsing; do not guess offsets.
        header += 2;
        if (fc & 0x8000) header += 4;
    }
    const uint8_t llc[] = {0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e};
    if (n < header + sizeof(llc)) return (frame_info_t){FRAME_INVALID, 0};
    if (memcmp(p + header, llc, sizeof(llc))) return result;
    size_t offset = header + sizeof(llc);
    if (n < offset + 4) return (frame_info_t){FRAME_INVALID, 0};
    size_t body = ((size_t)p[offset + 2] << 8) | p[offset + 3];
    if (p[offset] < 1 || p[offset] > 3 || body > n - offset - 4)
        return (frame_info_t){FRAME_INVALID, 0};
    result.kind = FRAME_EAPOL;
    if (p[offset + 1] == 3) { // Validate EAPOL-Key fixed fields and variable key data.
        if (body < 95) return (frame_info_t){FRAME_INVALID, 0};
        size_t key_data = ((size_t)p[offset + 97] << 8) | p[offset + 98];
        if (key_data != body - 95) return (frame_info_t){FRAME_INVALID, 0};
        unsigned flags = ((unsigned)p[offset + 5] << 8) | p[offset + 6];
        if ((flags & 8) && !(flags & 0xc00)) { // Pairwise keys, excluding request/error frames.
            bool ack = (flags & 0x80) != 0, mic = (flags & 0x100) != 0, secure = (flags & 0x200) != 0;
            if (ack && !mic && !secure) result.message = 1;
            else if (!ack && mic && !secure) result.message = 2;
            else if (ack && mic && secure) result.message = 3;
            else if (!ack && mic && secure) result.message = 4;
        }
    }
    return result;
}
