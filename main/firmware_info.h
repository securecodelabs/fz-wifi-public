#pragma once
#include "console.h"
#include "wifi_radio.h"
#include "esp_app_desc.h"
#include <stdio.h>

#ifdef FZWIFI_BUILD_METADATA
#include "fw_build_info.h"
#else
/* Host builds/source archives must not invent a firmware identity. */
#define FW_BUILD_VERSION "unknown"
#define FW_BUILD_GIT "unknown"
#define FW_BUILD_STATE "unknown"
#define FW_BUILD_UTC "unknown"
#endif

static void firmware_info_write(const console_output_t *output) {
    const esp_app_desc_t *app = esp_app_get_description();
    char sha[17], text[300];
    /* First 64 bits of the image's ELF SHA-256: a short build identifier. */
    for (unsigned i = 0; i < 8; ++i)
        snprintf(sha + 2 * i, 3, "%02x", app->app_elf_sha256[i]);
    snprintf(text, sizeof(text),
             "VERSION schema=1 app=fz-wifi version=%.31s git=%.40s state=%.7s "
             "profile=%s idf=%.31s built=%.16s elf=%s\r\n",
             FW_BUILD_VERSION, FW_BUILD_GIT, FW_BUILD_STATE,
             radio_deauth_supported() ? "wifi" : "wifi_legacy", app->idf_ver, FW_BUILD_UTC, sha);
    output->write(text);
}
