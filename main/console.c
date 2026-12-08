#include "console.h" // Declares the transport-independent parser and output interface.

void console_prompt_write(console_prompt_t *prompt, const char *text, void (*write)(const char *)) {
    if (prompt->visible) {
        write("\r\n"); // Keep responses and asynchronous records on their own lines.
        prompt->visible = false;
    }
    if (*text) write(text); // Empty text retires the prompt when Enter is pressed.
}

void console_prompt_show(console_prompt_t *prompt, void (*write)(const char *)) {
    if (!prompt->visible) {
        write("> ");
        prompt->visible = true;
    }
}

void console_feed(console_parser_t *parser, const console_output_t *output, // Use the caller's connection state.
                  const uint8_t *bytes, size_t length, console_command_handler_t handler) { // Accept a bounded batch.
    for (size_t index = 0; index < length; ++index) { // Preserve byte order across arbitrary reads.
        const uint8_t byte = bytes[index]; // Inspect one incoming character.
        if (byte == '\n' && parser->after_cr) { parser->after_cr = false; continue; }
        parser->after_cr = byte == '\r';
        if (byte == '\r' || byte == '\n') { // Accept CR, LF, and CRLF.
            output->write(""); // Retire an interactive prompt without echoing input.
            if (parser->rejected) { // Report invalid input once at the end of the line.
                output->write("error: invalid or too long command\r\n"); // Reply only on the originating connection.
            } else if (parser->used > 0) { // Ignore empty lines and the LF half of CRLF.
                parser->command[parser->used] = '\0'; // Terminate the bounded command string.
                handler(parser->command, output); // Execute synchronously in the application task.
            } // Finish handling the completed line.
            parser->used = 0; // Begin a fresh line.
            parser->rejected = false; // Recover after invalid input.
        } else if (parser->rejected) { // Discard an invalid line including any command-like suffix.
            continue; // Wait for its delimiter.
        } else if (byte == '\b' || byte == 127) { // Support both common backspace encodings.
            if (parser->used > 0) { // Avoid moving before the buffer.
                --parser->used; // Remove the last character without echoing.
            } // Finish editing.
        } else if (byte < 32 || byte > 126 || parser->used >= sizeof(parser->command) - 1) { // Validate before appending.
            parser->rejected = true; // Reject the whole line rather than truncating it.
        } else { // Accept a printable character with space remaining.
            parser->command[parser->used++] = (char)byte; // Save it for a later delimiter.
        } // Finish processing this character.
    } // Finish the batch without discarding an unfinished line.
} // End the shared parser.
