#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DEAUTH_FRAME_SIZE 26
#define DEAUTH_FRAME_LIMIT 6
#define DEAUTH_INTERVAL_US 100000u
#define DEAUTH_TIMEOUT_US 2000000u

// One bounded, retryable request per capture. A new request needs a new capture.
typedef struct {
    uint32_t capture_id, request_id;
    uint8_t bssid[6], client[6], channel;
    bool active;
    unsigned attempted, accepted;
    int error;
    uint64_t next_us, deadline_us;
    const char *state, *reason;
} deauth_job_t;
typedef enum { DEAUTH_NEW, DEAUTH_DUPLICATE, DEAUTH_CONFLICT, DEAUTH_USED, DEAUTH_INVALID } deauth_result_t;
void deauth_clear(deauth_job_t *job);
deauth_result_t deauth_begin(deauth_job_t *job, uint32_t capture_id, uint32_t request_id,
                             const uint8_t bssid[6], const uint8_t client[6], uint8_t channel,
                             uint64_t now, uint64_t capture_deadline);
void deauth_cancel(deauth_job_t *job, const char *reason);
void deauth_poll(deauth_job_t *job, uint64_t now);
// Pure encoder/validator shared by the scheduler and the narrow driver adapter.
bool deauth_frame_valid(const uint8_t *frame, size_t length);
void deauth_frame_make(uint8_t frame[DEAUTH_FRAME_SIZE], const uint8_t bssid[6],
                       const uint8_t client[6], bool from_ap);
