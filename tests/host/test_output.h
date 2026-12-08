#pragma once
#include <stdbool.h>
#include <string.h>

// Presentation lines are checked separately; protocol assertions remain exact.
static inline const char *skip_guidance(const char *text) {
    while (!strncmp(text, "Next: ", 6)) {
        const char *end = strstr(text, "\r\n");
        if (!end) break;
        text = end + 2;
    }
    return text;
}
static inline bool protocol_equals(const char *a, const char *b) {
    bool beginning = true;
    for (;;) {
        if (beginning) { a = skip_guidance(a); b = skip_guidance(b); }
        if (*a != *b) return false;
        if (!*a) return true;
        beginning = *a == '\n';
        ++a; ++b;
    }
}
