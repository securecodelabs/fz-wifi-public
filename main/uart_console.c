#include "uart_console.h" // Declares the UART module interface.
#include "wifi_service.h" // Hides the prompt until a terminal job finishes.
#include <stdint.h> // Provides uint8_t for received UART bytes.
#include <stdlib.h> // Declares abort for unrecoverable UART failures.
#include <string.h> // Provides strlen to measure outgoing response text.

#include "driver/uart.h" // Provides UART setup, receive, transmit, and drain functions.
#include "esp_err.h" // Provides ESP_ERROR_CHECK for ESP-IDF API failures.
#include "freertos/FreeRTOS.h" // Provides the millisecond-to-tick conversion macro.

#define COMMAND_UART UART_NUM_1 // Use UART1 independently of the disabled UART0 console.
#define COMMAND_TX_GPIO 43 // Send from ESP GPIO43 to Flipper RX on pin 14.
#define COMMAND_RX_GPIO 44 // Receive on ESP GPIO44 from Flipper TX on pin 13.
#define COMMAND_BAUD 115200 // Match Flipper and PuTTY: 115200 baud, 8N1, no flow control.
static console_parser_t parser; // Keep UART input separate from USB input.
static console_prompt_t prompt;

static void uart_write_raw(const char *text) { // Send one response from the single UART task.
    const size_t length = strlen(text); // Exclude the terminating NUL from the transmitted data.
    if (uart_write_bytes(COMMAND_UART, text, length) != (int)length) { // Check that all bytes were accepted.
        abort(); // Stop on a UART transmission failure rather than silently losing a response.
    } // Finish checking the transmission result.
} // End the response helper.

static void uart_console_write(const char *text) {
    console_prompt_write(&prompt, text, uart_write_raw);
}

static void uart_console_flush(void) { // Wait until all queued response bytes have left the UART.
    ESP_ERROR_CHECK(uart_wait_tx_done(COMMAND_UART, pdMS_TO_TICKS(1000))); // Fail if transmission cannot finish within one second.
} // End the transmit drain helper.

void uart_console_init(void) { // Configure and install the UART driver once at startup.
    parser = (console_parser_t){0}; // Start with an empty UART command.
    prompt = (console_prompt_t){0};
    const uart_config_t config = { // Describe the serial connection to Flipper.
        .baud_rate = COMMAND_BAUD, // Transmit and receive at 115200 bits per second.
        .data_bits = UART_DATA_8_BITS, // Use eight data bits for each character.
        .parity = UART_PARITY_DISABLE, // Do not send or expect a parity bit.
        .stop_bits = UART_STOP_BITS_1, // Use one stop bit per character.
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, // Do not use RTS/CTS flow control.
        .source_clk = UART_SCLK_DEFAULT, // Select ESP-IDF's default UART clock source.
    }; // Finish the settings; unspecified fields are initialized to zero.

    ESP_ERROR_CHECK(uart_param_config(COMMAND_UART, &config)); // Apply the communication settings.
    ESP_ERROR_CHECK(uart_set_pin(COMMAND_UART, COMMAND_TX_GPIO, COMMAND_RX_GPIO, // Route UART1 through GPIO43/44.
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE)); // Leave unused RTS/CTS pins unchanged.
    ESP_ERROR_CHECK(uart_driver_install(COMMAND_UART, 1024, 0, 0, NULL, 0)); // Allocate a receive buffer, with direct FIFO transmission and no event queue.
} // End UART initialization.

const console_output_t *uart_console_output(void) { // Expose the UART response operations.
    static const console_output_t output = {uart_console_write, uart_console_flush}; // Keep callbacks valid for the application lifetime.
    return &output; // Select UART for replies to UART commands.
} // End the output accessor.

void uart_console_poll(console_command_handler_t handler) { // Process one bounded batch per application iteration.
    uint8_t received[32]; // Limit work so USB input also gets serviced.
    const int count = uart_read_bytes(COMMAND_UART, received, sizeof(received), pdMS_TO_TICKS(10)); // Yield while waiting for UART input.
    if (count < 0) { // Detect a UART driver failure.
        abort(); // Stop rather than processing an invalid byte count.
    } // Finish checking the receive result.
    console_feed(&parser, uart_console_output(), received, (size_t)count, handler); // Parse and reply on this connection.
    if (!parser.used && !parser.rejected && wifi_service_prompt_ready(uart_console_output())) {
        console_prompt_show(&prompt, uart_write_raw);
    }
} // Return to service the other connection.
