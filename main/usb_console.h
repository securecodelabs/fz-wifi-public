#pragma once
#include "console.h"

// Start one CDC-ACM interface using the ESP32-S2's internal USB PHY.
void usb_console_init(void);
// Called only from the application task; USB callbacks never execute commands.
void usb_console_poll(console_command_handler_t handler);
