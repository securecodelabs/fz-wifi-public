#include "wifi_service.h" // Services asynchronous Wi-Fi jobs without blocking console input.
#include "commands.h" // Provides the shared command registry and handlers.
#include "uart_console.h" // Provides the Flipper UART transport.
#include "usb_console.h" // Provides the direct USB CDC transport.

void app_main(void) { // ESP-IDF starts this application task after system initialization.
    uart_console_init(); // Configure GPIO43/44 for the Flipper connection.
    usb_console_init(); // Start TinyUSB's background USB service task.
    commands_print_ready(uart_console_output()); // Announce startup over UART.
    for (;;) { // Serialize all command execution in this task.
        uart_console_poll(commands_execute); // Read a bounded UART batch and yield while waiting.
        usb_console_poll(commands_execute); // Apply USB session changes and read a bounded input batch.
        wifi_service_poll(); // Service radio jobs only after pending USB disconnect cleanup.
    } // Continue until a reset command restarts the board.
} // End the application entry point.
