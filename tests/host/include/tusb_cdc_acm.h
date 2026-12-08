#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define TINYUSB_CDC_ACM_0 0
#define TINYUSB_USBDEV_0 0
typedef struct {
    struct { bool dtr; bool rts; } line_state_changed_data;
} cdcacm_event_t;
typedef struct {
    int usb_dev;
    int cdc_port;
    void (*callback_line_state_changed)(int interface, cdcacm_event_t *event);
} tinyusb_config_cdcacm_t;
esp_err_t tusb_cdc_acm_init(const tinyusb_config_cdcacm_t *config);
size_t tinyusb_cdcacm_write_queue(int interface, const uint8_t *data, size_t size);
esp_err_t tinyusb_cdcacm_write_flush(int interface, uint32_t timeout);
esp_err_t tinyusb_cdcacm_read(int interface, uint8_t *data, size_t capacity, size_t *size);
