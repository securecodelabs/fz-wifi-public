#pragma once
#include <stddef.h>
#include <stdint.h>
// Inspect only complete, FCS-stripped 802.11 frames; never access unchecked offsets.
typedef enum { FRAME_IGNORE, FRAME_INVALID, FRAME_CONTEXT, FRAME_AUTH, FRAME_EAPOL } frame_kind_t;
typedef struct { frame_kind_t kind; unsigned message; } frame_info_t;
frame_info_t wifi_frame_inspect(const uint8_t *frame, size_t length, const uint8_t bssid[6]);
typedef enum { PMF_UNKNOWN, PMF_DISABLED, PMF_CAPABLE, PMF_REQUIRED } wifi_pmf_t;
wifi_pmf_t wifi_frame_pmf(const uint8_t *frame, size_t length, const uint8_t bssid[6]);
const char *wifi_pmf_name(wifi_pmf_t pmf);
