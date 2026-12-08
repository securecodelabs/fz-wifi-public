# The official board includes ESP32-S2 revision 0 parts affected by USB-105.
# A generated sdkconfig can override sdkconfig.defaults, so check the resolved choice.
# https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32s2/03-errata-description/esp32s2/usb-otg-abnormal-data-ahb-arbitration.html
if(CMAKE_BUILD_EARLY_EXPANSION)
    return() # IDF discovers component dependencies before loading resolved Kconfig values.
endif()
if(NOT CONFIG_TINYUSB_MODE_SLAVE OR CONFIG_TINYUSB_MODE_DMA)
    message(FATAL_ERROR
        "FZ Wi-Fi requires TinyUSB Slave/IRQ mode for ESP32-S2 revision 0 (USB-105). "
        "Set CONFIG_TINYUSB_MODE_SLAVE=y and disable CONFIG_TINYUSB_MODE_DMA in "
        "sdkconfig.<environment>, or regenerate that configuration from sdkconfig.defaults.")
endif()
