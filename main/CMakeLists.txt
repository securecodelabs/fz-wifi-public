include("${CMAKE_CURRENT_LIST_DIR}/../cmake/usb_transport.cmake")

idf_component_register(
    SRCS "main.c" "console.c" "uart_console.c" "usb_console.c" "commands.c"
         "wifi_frames.c" "wifi_clients.c" "capture.c" "wifi_service.c" "wifi_radio.c" "wifi_scan.c" "deauth.c" "radio_tx_gate.c"
    INCLUDE_DIRS "." "${CMAKE_BINARY_DIR}/generated"
    REQUIRES esp_driver_uart esp_system esp_app_format esp_hw_support esp_tinyusb esp_wifi esp_event esp_timer nvs_flash
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE FZWIFI_BUILD_METADATA=1)
