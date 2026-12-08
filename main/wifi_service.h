#pragma once
#include "console.h"
// All service APIs run on the application task; only the radio receiver runs elsewhere.
void wifi_service_command(int argc, const char *const *argv, const console_output_t *output);
void wifi_service_poll(void);
void wifi_service_disconnect(const console_output_t *output);
void wifi_service_shutdown(void);
// Terminal jobs print their own completion before the transport restores its prompt.
bool wifi_service_prompt_ready(const console_output_t *output);
// Print only commands whose service prerequisites hold for this connection now.
void wifi_service_suggest(const console_output_t *output);
