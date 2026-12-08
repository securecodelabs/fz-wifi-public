# This backend depends on a private driver ABI. Fail closed on SDK changes.
idf_build_get_property(radio_idf_version IDF_VER)
if(NOT IDF_TARGET STREQUAL "esp32s2" OR NOT radio_idf_version STREQUAL "5.4.0")
    message(FATAL_ERROR "Deauth backend requires ESP32-S2 / ESP-IDF 5.4.0")
endif()
set(radio_archive "$ENV{IDF_PATH}/components/esp_wifi/lib/esp32s2/libnet80211.a")
set(radio_object "${CMAKE_BINARY_DIR}/radio_backend/ieee80211_output.o")
set(radio_prepare "${CMAKE_SOURCE_DIR}/scripts/prepare_radio_backend.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${radio_archive}" "${radio_prepare}")
execute_process(COMMAND "${PYTHON}" "${radio_prepare}"
    --archive "${radio_archive}" --output "${radio_object}"
    --ar "${CMAKE_AR}" --objcopy "${CMAKE_OBJCOPY}" --nm "${CMAKE_NM}"
    RESULT_VARIABLE radio_prepare_result)
if(NOT radio_prepare_result EQUAL 0)
    message(FATAL_ERROR "Could not prepare the pinned radio backend")
endif()
idf_component_get_property(main_library main COMPONENT_LIB)
target_compile_definitions(${main_library} PRIVATE FZWIFI_DEAUTH_TX=1)
idf_build_get_property(project_elf EXECUTABLE)
# An explicit object precedes archives: the SDK's matching archive member is not
# extracted. Only its sanity-check symbol is weak; the application gate wins.
# PlatformIO drops CMake EXTERNAL_OBJECT sources. A linker option preserves the
# explicit-object ordering in both CMake and PlatformIO's imported code model.
target_link_options(${project_elf} PRIVATE "-Wl,${radio_object}")
set_property(TARGET ${project_elf} APPEND PROPERTY LINK_DEPENDS "${radio_object}")
