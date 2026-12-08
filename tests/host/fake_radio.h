#pragma once
#include "wifi_radio.h"
extern int fake_radio_error;
extern unsigned fake_scan_starts, fake_capture_starts, fake_capture_stops, fake_scan_cancels;
extern bool fake_scan_ready, fake_passive;
extern uint64_t fake_now;
extern uint64_t fake_tx_delay;
extern bool fake_deauth_supported;
extern unsigned fake_tx_calls;
extern int fake_tx_error;
extern uint8_t fake_tx_frame[26], fake_tx_channel;
void fake_receive(const uint8_t *frame, size_t size, uint8_t channel, int8_t rssi);
void fake_scan_complete(void);
void fake_scan_progress(unsigned completed, unsigned total, unsigned channel);

/* Supply the next scan snapshot; production SDK behavior is replaced only here. */
void fake_scan_results(const radio_ap_t *aps, unsigned count, unsigned total);
