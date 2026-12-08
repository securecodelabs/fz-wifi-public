cmake_minimum_required(VERSION 3.16)
set(IDF_TARGET esp32s2)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Generate before component configuration (PlatformIO also refreshes on every run).
# Use ESP-IDF's configured interpreter, including its project-local environment.
execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/scripts/build_info.py"
    --project "${CMAKE_SOURCE_DIR}" --output "${CMAKE_BINARY_DIR}/generated/fw_build_info.h"
    RESULT_VARIABLE FZWIFI_INFO_RESULT)
if(NOT FZWIFI_INFO_RESULT EQUAL 0)
    message(FATAL_ERROR "Could not generate firmware build information")
endif()
project(flipper_wifi_counter)
add_custom_target(fzwifi_build_info ALL
    COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/scripts/build_info.py"
        --project "${CMAKE_SOURCE_DIR}" --output "${CMAKE_BINARY_DIR}/generated/fw_build_info.h"
    BYPRODUCTS "${CMAKE_BINARY_DIR}/generated/fw_build_info.h" VERBATIM)
add_dependencies(__idf_main fzwifi_build_info)
option(FZWIFI_DEAUTH_TX "Enable the pinned ESP32-S2 targeted TX backend" OFF)
if(FZWIFI_DEAUTH_TX)
    include(cmake/deauth_backend.cmake)
endif()
