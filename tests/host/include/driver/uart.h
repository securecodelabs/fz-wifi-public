#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

// Only the ESP-IDF surface used by production code is simulated here.
typedef int uart_port_t;
enum {
    UART_NUM_1 = 1,
    UART_DATA_8_BITS = 3,
    UART_PARITY_DISABLE = 0,
    UART_STOP_BITS_1 = 1,
    UART_HW_FLOWCTRL_DISABLE = 0,
    UART_SCLK_DEFAULT = 0,
    UART_PIN_NO_CHANGE = -1
};
typedef struct {
    int baud_rate;
    int data_bits;
    int parity;
    int stop_bits;
    int flow_ctrl;
    int source_clk;
} uart_config_t;

esp_err_t uart_param_config(uart_port_t port, const uart_config_t *config);
esp_err_t uart_set_pin(uart_port_t port, int tx, int rx, int rts, int cts);
esp_err_t uart_driver_install(uart_port_t port, int rx_size, int tx_size,
                             int queue_size, void *queue, int flags);
int uart_write_bytes(uart_port_t port, const void *data, size_t length);
int uart_read_bytes(uart_port_t port, void *buffer, uint32_t length, TickType_t timeout);
esp_err_t uart_wait_tx_done(uart_port_t port, TickType_t timeout);
