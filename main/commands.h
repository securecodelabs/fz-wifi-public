#pragma once
#include "console.h"

// Print the registry-generated banner on an initialized connection.
void commands_print_ready(const console_output_t *output);

// Execute one NUL-terminated command and reply through its originating connection.
// show prints the greeting; reset acknowledges, drains output, and reboots.
void commands_execute(const char *command, const console_output_t *output);
