#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct {
    const char **string_descriptor;
    int string_descriptor_count;
    bool external_phy;
} tinyusb_config_t;
esp_err_t tinyusb_driver_install(const tinyusb_config_t *config);
bool tud_cdc_n_connected(uint8_t interface);
void tud_cdc_n_read_flush(uint8_t interface);
bool tud_cdc_n_write_clear(uint8_t interface);
