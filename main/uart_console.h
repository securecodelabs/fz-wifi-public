#pragma once
#include "console.h"

// Initialize once; UART driver failures abort the application.
void uart_console_init(void);
// Process at most 32 bytes, waiting at most 10 ms so USB is also serviced.
void uart_console_poll(console_command_handler_t handler);
// Output operations are called only by the application task.
const console_output_t *uart_console_output(void);
