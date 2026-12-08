#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Output belongs to the connection that supplied the command; callbacks run in the application task.
typedef struct {
    void (*write)(const char *text);
    void (*flush)(void);
} console_output_t;

// Each connection owns its parser, so unfinished lines never cross transports.
typedef struct {
    char command[64];
    size_t used;
    bool rejected;
    bool after_cr; // Consume CRLF as one delimiter, including across reads.
} console_parser_t;

// Presentation state belongs to each transport, separate from command parsing.
typedef struct { bool visible; } console_prompt_t;
void console_prompt_write(console_prompt_t *prompt, const char *text, void (*write)(const char *));
void console_prompt_show(console_prompt_t *prompt, void (*write)(const char *));

typedef void (*console_command_handler_t)(const char *command, const console_output_t *output);

// Feed arbitrary byte chunks; the handler sees a command only until it returns.
void console_feed(console_parser_t *parser, const console_output_t *output,
                  const uint8_t *bytes, size_t length, console_command_handler_t handler);
