#pragma once
#include <stdint.h>
typedef struct {
    char idf_ver[32];
    uint8_t app_elf_sha256[32];
} esp_app_desc_t;
static inline const esp_app_desc_t *esp_app_get_description(void) {
    static const esp_app_desc_t descriptor = {.idf_ver = "v5.4.1-test",
        .app_elf_sha256 = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef}};
    return &descriptor;
}
