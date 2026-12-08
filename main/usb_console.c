#include "wifi_service.h" // Cancels jobs belonging to a closed USB session.
#include "usb_console.h" // Declares the USB transport interface.
#include "commands.h" // Supplies the registry-generated connection banner.
#include "esp_mac.h" // Reads the factory MAC for a stable, board-specific USB serial number.
#include "freertos/FreeRTOS.h" // Supplies tick conversion for bounded output waits.
#include "freertos/task.h" // Lets USB transfers finish before a software reset.
#include "tinyusb.h" // Installs the TinyUSB device stack and descriptors.
#include "tusb_cdc_acm.h" // Supplies the CDC-ACM byte-stream API.
#include <stdatomic.h> // Shares session changes safely with the USB service task.
#include <stdio.h> // Formats the board's USB serial number.
#include <string.h> // Measures outgoing text without its terminating NUL.

#define USB_PORT TINYUSB_CDC_ACM_0 // Expose exactly one virtual serial port.
static console_parser_t parser; // Keep USB input independent of UART input.
static console_prompt_t prompt;
static atomic_uint session_epoch; // Changes whenever the terminal opens or closes.
static atomic_bool session_open; // Tracks the terminal's DTR signal.
static unsigned observed_epoch; // Records the session currently owned by the application task.
static char serial_number[20]; // Hold FZWIFI- plus twelve MAC hex digits and NUL.
static const char *strings[] = {"\x09\x04", "Espressif Systems", "FZ Wi-Fi Commands", serial_number, "Command console"}; // USB string indexes match the default CDC descriptors.

static bool connected(void) { // Check both the host connection and the current application session.
    return tud_cdc_n_connected(USB_PORT) && atomic_load(&session_epoch) == observed_epoch; // Never send an old reply to a new session.
} // End connection checking.

static void usb_write_raw(const char *text) { // Queue a reply from the application task only.
    size_t remaining = strlen(text); // Do not send the string terminator.
    while (remaining > 0 && connected()) { // Bound progress by the finite response length.
        const size_t written = tinyusb_cdcacm_write_queue(USB_PORT, (const uint8_t *)text, remaining); // Handle partial FIFO writes.
        const esp_err_t result = tinyusb_cdcacm_write_flush(USB_PORT, pdMS_TO_TICKS(100)); // Give the host a bounded opportunity to consume output.
        if (result != ESP_OK || written == 0) { // A stalled or unplugged host must not reboot or hang the board.
            (void)tud_cdc_n_write_clear(USB_PORT); // Discard queued output that could otherwise leak into a later session.
            return; // Allow UART servicing to continue.
        } // Finish checking progress.
        text += written; // Advance past bytes accepted by the stack.
        remaining -= written; // Continue only if part of the response remains.
    } // Finish or stop when the connection closes.
} // End USB text output.

static void usb_write(const char *text) {
    console_prompt_write(&prompt, text, usb_write_raw);
}

static void usb_flush(void) { // Make a bounded attempt to deliver the reset acknowledgement.
    if (connected()) { // Avoid waiting for an absent terminal.
        (void)tinyusb_cdcacm_write_flush(USB_PORT, pdMS_TO_TICKS(100)); // Drain the software FIFO without aborting on disconnection.
        vTaskDelay(pdMS_TO_TICKS(50)); // Allow the submitted USB packet to complete before esp_restart disconnects USB.
    } // A disconnected host cannot be guaranteed to receive an acknowledgement.
} // End the reset drain operation.

static const console_output_t output = {usb_write, usb_flush}; // Route all USB command replies back to USB.

static void line_state_changed(int interface, cdcacm_event_t *event) { // Runs in TinyUSB's service task.
    (void)interface; // Only one CDC interface is configured.
    const bool open = event->line_state_changed_data.dtr; // DTR identifies whether a terminal owns the port.
    if (atomic_exchange(&session_open, open) != open) { // Ignore RTS-only changes and duplicate events.
        if (!open) { // Drop old buffered bytes when a terminal closes.
            tud_cdc_n_read_flush(USB_PORT); // Prevent an old suffix from entering a later session.
            (void)tud_cdc_n_write_clear(USB_PORT); // Discard any queued reply for the closed session.
        } // Finish clearing transport buffers.
        atomic_fetch_add(&session_epoch, 1); // Ask the application task to clear its parser, without executing commands here.
    } // Finish handling a DTR transition.
} // End the line-state callback.

void tud_umount_cb(void) { // TinyUSB invokes this when the host unconfigures the device.
    atomic_store(&session_open, false); // Mark the terminal as disconnected.
    atomic_fetch_add(&session_epoch, 1); // Invalidate partial commands even if no DTR-close event arrives.
} // End the unmount callback.

void usb_console_init(void) { // Initialize before the application starts polling.
    parser = (console_parser_t){0}; // Clear any partial USB command.
    prompt = (console_prompt_t){0};
    atomic_store(&session_epoch, 0); // Start before the first host session.
    atomic_store(&session_open, false); // No terminal is open yet.
    observed_epoch = 0; // Match the initial session generation.
    uint8_t mac[6]; // Receive the factory identity without starting Wi-Fi.
    ESP_ERROR_CHECK(esp_efuse_mac_get_default(mac)); // Require a stable USB identity for Windows COM-port assignment.
    (void)snprintf(serial_number, sizeof(serial_number), "FZWIFI-%02X%02X%02X%02X%02X%02X", // Use only USB-safe ASCII characters.
                   (unsigned)mac[0], (unsigned)mac[1], (unsigned)mac[2], (unsigned)mac[3], (unsigned)mac[4], (unsigned)mac[5]); // Format all six bytes.
    const tinyusb_config_t config = { // Use Espressif's default single-CDC device and configuration descriptors.
        .string_descriptor = strings, // Identify the application instead of the ROM bootloader.
        .string_descriptor_count = sizeof(strings) / sizeof(strings[0]), // Include language, manufacturer, product, serial, and interface.
        .external_phy = false, // Use the board's existing USB wiring and internal PHY.
    }; // Unspecified fields select the stack defaults.
    ESP_ERROR_CHECK(tinyusb_driver_install(&config)); // Start the background USB service.
    const tinyusb_config_cdcacm_t cdc = { // Configure one application-owned serial interface.
        .usb_dev = TINYUSB_USBDEV_0, // Select the ESP32-S2 USB controller.
        .cdc_port = USB_PORT, // Select the first and only CDC port.
        .callback_line_state_changed = line_state_changed, // Track sessions while leaving RX bytes in TinyUSB's buffered FIFO.
    }; // No receive callback copies or drops input in an application queue.
    ESP_ERROR_CHECK(tusb_cdc_acm_init(&cdc)); // Enable CDC read/write operations.
} // End USB setup.

static void apply_session_change(void) { // Application task only; callbacks publish the epoch.
    const unsigned epoch = atomic_load(&session_epoch); // Snapshot callback-owned session state.
    if (epoch != observed_epoch) { // Detect even a close and reopen between polls.
        wifi_service_disconnect(&output); // Release the old session before adopting the new epoch.
        parser = (console_parser_t){0}; // Never join partial commands across terminal sessions.
        prompt = (console_prompt_t){0};
        observed_epoch = epoch; // Adopt the new session before sending its banner.
        if (connected()) { // Announce only when a terminal is ready to receive.
            commands_print_ready(&output); // Generate the banner from the shared registry.
        } // Finish the connection announcement.
    } // Finish applying session changes.
}

void usb_console_poll(console_command_handler_t handler) { // Runs before radio jobs in the application task.
    apply_session_change();
    if (!connected()) { // Leave UART usable when USB is absent or closed.
        apply_session_change(); // Catch a disconnect that arrived during the initial session check/banner.
        return; // Do not wait for a USB terminal.
    } // Finish the connection check.
    uint8_t received[32]; // Limit work so UART also gets serviced.
    size_t count = 0; // Receive the number of buffered USB bytes.
    ESP_ERROR_CHECK(tinyusb_cdcacm_read(USB_PORT, received, sizeof(received), &count)); // Read without blocking; FIFO backpressure handles bursts.
    for (size_t index = 0; index < count && connected(); ++index) { // Drop the rest of a batch if the session changes during processing.
        console_feed(&parser, &output, received + index, 1, handler); // Execute complete commands in the application task, never a USB callback.
    } // Finish this USB batch.
    if (connected() && !parser.used && !parser.rejected && wifi_service_prompt_ready(&output)) {
        console_prompt_show(&prompt, usb_write_raw);
    }
    apply_session_change(); // Input/reply processing can yield to a disconnect; cancel before radio polling.
} // Return to service radio jobs, then UART again.
