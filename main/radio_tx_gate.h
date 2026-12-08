#pragma once
#include <stdint.h>
// Adapter-private, single-call grant; only present in the optional build.
void radio_tx_gate_open(const uint8_t *frame);
void radio_tx_gate_close(void);
