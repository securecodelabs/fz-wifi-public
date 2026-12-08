// This executable links the unmodified production C files, not a parser copy.
// The fake SDK supplies byte streams, records output, and intercepts reboot.
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "commands.h"
#include "wifi_service.h"
#include "fake_radio.h"
#include "uart_console.h"
#include "usb_console.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"
#include "esp_mac.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "esp_system.h"

void app_main(void);

#define UNKNOWN "error: unknown command; use show or reset or help or status or version or wifi or scan or target or clients or capture or stop or audit or deauth\r\n"
#define INVALID "error: invalid or too long command\r\n"
#define GREETING "hi, world\r\n"
#define IDLE_GUIDANCE "Next: scan - scan for access points\r\nNext: help - list command syntax\r\n"
#define TARGET_GUIDANCE "Next: clients watch 30 - observe clients and print results automatically; replaces the list\r\n" \
                        "Next: clients start 30 - observe in background; replaces the list\r\n" \
                        "Next: capture stream 60 - passive capture; enable PuTTY logging first\r\n" \
                        "Next: audit - review the selected AP configuration\r\n"
#define READY "ready: show, reset, help, status, version, wifi, scan, target, clients, capture, stop, audit, deauth\r\n"
enum { INPUT_FINISHED = 1, BOARD_RESTARTED = 2 };

static struct {
    const uint8_t *input;
    size_t input_size;
    size_t input_position;
    size_t chunk_size;
    bool idle_next;
    unsigned idle_reads;
    char output[65536];
    size_t output_size;
    unsigned config_calls;
    unsigned pin_calls;
    unsigned install_calls;
    unsigned flush_calls;
    unsigned restart_calls;
    bool drained;
    bool reset_order_valid;
    uart_config_t config;
    int tx_pin;
    int rx_pin;
    int rx_size;
    int tx_size;
    void (*on_read)(void); // Drive asynchronous events while running the real app_main loop.
} fake;
static struct {
    bool connected;
    bool timeout;
    bool no_progress;
    bool disconnect_on_write;
    bool disconnect_on_read;
    const uint8_t *input;
    size_t size;
    size_t position;
    size_t chunk;
    size_t write_chunk;
    char output[65536];
    size_t output_size;
    unsigned installs;
    unsigned cdc_inits;
    unsigned flushes;
    unsigned clears;
    unsigned delays;
    unsigned reads;
    bool reset_order_valid;
    char serial[20];
    void (*line_state)(int, cdcacm_event_t *);
} usb;
void tud_umount_cb(void);
static jmp_buf stop;
static unsigned passed;
static unsigned failed;

static void require(bool condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "Fake SDK contract failure: %s\n", message);
        exit(EXIT_FAILURE);
    }
}

static void check(const char *name, bool condition) {
    printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    if (condition) { ++passed; } else { ++failed; }
}

// Existing protocol checks ignore only standalone presentation prompts. Exact
// prompt bytes and asynchronous boundaries are checked separately below.
static bool protocol_equals(const char *actual, const char *expected) {
    char clean[8192];
    size_t used = 0;
    bool line_start = true;
    while (*actual) {
        if (line_start && !strncmp(actual, "> ", 2) &&
            (!actual[2] || !strncmp(actual + 2, "\r\n", 2))) {
            actual += 2;
            if (*actual) actual += 2;
            continue;
        }
        if (line_start && !strncmp(actual, "Next: ", 6)) {
            const char *end = strstr(actual, "\r\n");
            if (!end) return false;
            actual = end + 2;
            continue;
        }
        // Test helpers can clear recorded bytes while a prompt is still visible.
        if (!used && !strncmp(actual, "\r\n", 2)) { actual += 2; continue; }
        if (used + 1 >= sizeof(clean)) return false;
        line_start = *actual == '\n';
        clean[used++] = *actual++;
    }
    clean[used] = 0;
    return !strcmp(clean, expected);
}

static void prepare(const void *input, size_t size, size_t chunk_size) {
    memset(&fake, 0, sizeof(fake));
    fake.input = input;
    fake.input_size = size;
    fake.chunk_size = chunk_size;
    fake.idle_next = true;
}

esp_err_t uart_param_config(uart_port_t port, const uart_config_t *config) {
    require(port == UART_NUM_1, "wrong UART port");
    fake.config = *config;
    ++fake.config_calls;
    return ESP_OK;
}

esp_err_t uart_set_pin(uart_port_t port, int tx, int rx, int rts, int cts) {
    require(port == UART_NUM_1, "wrong pin mapping port");
    require(rts == UART_PIN_NO_CHANGE && cts == UART_PIN_NO_CHANGE, "unexpected flow-control pins");
    fake.tx_pin = tx;
    fake.rx_pin = rx;
    ++fake.pin_calls;
    return ESP_OK;
}

esp_err_t uart_driver_install(uart_port_t port, int rx_size, int tx_size,
                             int queue_size, void *queue, int flags) {
    require(port == UART_NUM_1, "wrong driver port");
    require(queue_size == 0 && queue == NULL && flags == 0, "unexpected driver options");
    fake.rx_size = rx_size;
    fake.tx_size = tx_size;
    ++fake.install_calls;
    return ESP_OK;
}

int uart_write_bytes(uart_port_t port, const void *data, size_t length) {
    require(port == UART_NUM_1, "wrong transmit port");
    require(fake.output_size + length < sizeof(fake.output), "test output buffer overflow");
    // NUL bytes on the wire would break text terminals; fail if one is sent.
    require(memchr(data, '\0', length) == NULL, "transmitted a terminating NUL");
    memcpy(fake.output + fake.output_size, data, length);
    fake.output_size += length;
    fake.output[fake.output_size] = '\0';
    fake.drained = false;
    return (int)length;
}

int uart_read_bytes(uart_port_t port, void *buffer, uint32_t length, TickType_t timeout) {
    require(port == UART_NUM_1, "wrong receive port");
    require(timeout > 0, "busy polling instead of waiting for input");
    if (fake.on_read) { fake.on_read(); return 0; }
    // Inject an empty read before each batch to model typing pauses/timeouts.
    if (fake.idle_next) {
        fake.idle_next = false;
        ++fake.idle_reads;
        return 0;
    }
    if (fake.input_position == fake.input_size) {
        longjmp(stop, INPUT_FINISHED);
    }
    size_t available = fake.input_size - fake.input_position;
    if (available > fake.chunk_size) { available = fake.chunk_size; }
    if (available > length) { available = length; }
    memcpy(buffer, fake.input + fake.input_position, available);
    fake.input_position += available;
    fake.idle_next = true;
    return (int)available;
}

esp_err_t uart_wait_tx_done(uart_port_t port, TickType_t timeout) {
    require(port == UART_NUM_1, "wrong drain port");
    require(timeout == pdMS_TO_TICKS(1000), "unexpected drain timeout");
    ++fake.flush_calls;
    fake.drained = true;
    return ESP_OK;
}

_Noreturn void esp_restart(void) {
    ++fake.restart_calls;
    // Ensure the acknowledgement existed and was drained BEFORE reset.
    usb.reset_order_valid = usb.flushes > 0 && usb.delays == 1 &&
        protocol_equals(usb.output, "restarting\r\n");
    fake.reset_order_valid = fake.drained && fake.flush_calls == 1 &&
        protocol_equals(fake.output, "restarting\r\n");
    longjmp(stop, BOARD_RESTARTED);
}

static void stream_case(const char *name, const void *input, size_t size,
                        size_t chunk_size, const char *expected, int expected_stop) {
    prepare(input, size, chunk_size);
    const int reason = setjmp(stop);
    if (reason == 0) {
        uart_console_init();
        for (;;) { uart_console_poll(commands_execute); }
        require(false, "receive loop unexpectedly returned");
    }
    const bool reset_ok = expected_stop == BOARD_RESTARTED ?
        (fake.restart_calls == 1 && fake.reset_order_valid) :
        (fake.restart_calls == 0 && fake.flush_calls == 0);
    const bool output_ok = protocol_equals(fake.output, expected);
    check(name, reason == expected_stop && output_ok && reset_ok && fake.idle_reads > 0);
    if (!output_ok) {
        fprintf(stderr, "  expected: [%s]\n  actual:   [%s]\n", expected, fake.output);
    }
}

#define STREAM(name, input, chunk, output) \
    stream_case(name, input, sizeof(input) - 1, chunk, output, INPUT_FINISHED)

static void startup_case(void) {
    prepare(NULL, 0, 32);
    const int reason = setjmp(stop);
    if (reason == 0) { app_main(); }
    check("startup announces registry exactly once", reason == INPUT_FINISHED && protocol_equals(fake.output, READY));
    check("startup initializes each UART service once", fake.config_calls == 1 && fake.pin_calls == 1 && fake.install_calls == 1);
    check("UART uses 115200 baud and 8N1 without flow control", fake.config.baud_rate == 115200 &&
          fake.config.data_bits == UART_DATA_8_BITS && fake.config.parity == UART_PARITY_DISABLE &&
          fake.config.stop_bits == UART_STOP_BITS_1 && fake.config.flow_ctrl == UART_HW_FLOWCTRL_DISABLE);
    check("official board uses TX43 and RX44", fake.tx_pin == 43 && fake.rx_pin == 44);
    check("UART has receive buffering and direct transmit", fake.rx_size == 1024 && fake.tx_size == 0);
}

static void registry_case(void) {
    prepare(NULL, 0, 32);
    commands_print_ready(uart_console_output());
    check("startup lists registered commands", protocol_equals(fake.output, READY));
    prepare(NULL, 0, 32);
    commands_execute("show", uart_console_output());
    check("direct show dispatch prints exact greeting", protocol_equals(fake.output, GREETING));
    prepare(NULL, 0, 32);
    commands_execute("missing", uart_console_output());
    check("unknown command suggests registry names", protocol_equals(fake.output, UNKNOWN));
    prepare(NULL, 0, 32);
    unsigned scans = fake_scan_starts, captures = fake_capture_starts, requests = fake_tx_calls;
    commands_execute("version", uart_console_output());
    check("version reports explicit unknown host Git identity", strstr(fake.output,
          "VERSION schema=1 app=fz-wifi version=unknown git=unknown state=unknown") != NULL);
    check("version reports real descriptor and profile", strstr(fake.output, "profile=wifi_legacy idf=v5.4.1-test") &&
          strstr(fake.output, "elf=0123456789abcdef"));
    check("version does not run a radio job or reset", scans == fake_scan_starts && captures == fake_capture_starts &&
          requests == fake_tx_calls && !fake.restart_calls);
    prepare(NULL, 0, 32);
    commands_execute("version extra", uart_console_output());
    check("version rejects extra arguments", protocol_equals(fake.output, "error: usage: version\r\n"));
}

esp_err_t esp_efuse_mac_get_default(uint8_t *mac) {
    const uint8_t identity[] = {0x02, 0x12, 0x34, 0x56, 0xab, 0xcd};
    memcpy(mac, identity, sizeof(identity));
    return ESP_OK;
}

esp_err_t tinyusb_driver_install(const tinyusb_config_t *config) {
    require(!config->external_phy, "USB must use the internal PHY");
    require(config->string_descriptor_count == 5, "unexpected USB string indexes");
    require(strcmp(config->string_descriptor[2], "FZ Wi-Fi Commands") == 0, "missing USB product name");
    snprintf(usb.serial, sizeof(usb.serial), "%s", config->string_descriptor[3]);
    ++usb.installs;
    return ESP_OK;
}

esp_err_t tusb_cdc_acm_init(const tinyusb_config_cdcacm_t *config) {
    require(config->usb_dev == 0 && config->cdc_port == 0, "unexpected USB interface");
    usb.line_state = config->callback_line_state_changed;
    require(usb.line_state != NULL, "missing USB session callback");
    ++usb.cdc_inits;
    return ESP_OK;
}

bool tud_cdc_n_connected(uint8_t interface) {
    require(interface == 0, "wrong USB connection interface");
    return usb.connected;
}

void tud_cdc_n_read_flush(uint8_t interface) {
    require(interface == 0, "wrong USB RX flush interface");
    usb.position = usb.size;
}

bool tud_cdc_n_write_clear(uint8_t interface) {
    require(interface == 0, "wrong USB TX clear interface");
    ++usb.clears;
    return true;
}

static void usb_connect(bool connected) {
    usb.connected = connected;
    cdcacm_event_t event = {.line_state_changed_data = {.dtr = connected, .rts = true}};
    usb.line_state(0, &event);
}

size_t tinyusb_cdcacm_write_queue(int interface, const uint8_t *data, size_t size) {
    require(interface == 0 && usb.connected, "USB write without an open terminal");
    if (usb.disconnect_on_write) {
        usb_connect(false);
        return 0;
    }
    if (usb.no_progress) { return 0; }
    if (size > usb.write_chunk) { size = usb.write_chunk; }
    require(usb.output_size + size < sizeof(usb.output), "USB output overflow");
    require(memchr(data, '\0', size) == NULL, "USB transmitted a NUL terminator");
    memcpy(usb.output + usb.output_size, data, size);
    usb.output_size += size;
    usb.output[usb.output_size] = '\0';
    return size;
}

esp_err_t tinyusb_cdcacm_write_flush(int interface, uint32_t timeout) {
    require(interface == 0 && timeout == pdMS_TO_TICKS(100), "USB flush must be bounded");
    ++usb.flushes;
    return usb.timeout ? -1 : ESP_OK;
}

esp_err_t tinyusb_cdcacm_read(int interface, uint8_t *data, size_t capacity, size_t *size) {
    require(interface == 0, "wrong USB read interface");
    ++usb.reads;
    *size = usb.size - usb.position;
    if (*size > usb.chunk) { *size = usb.chunk; }
    if (*size > capacity) { *size = capacity; }
    if (*size > 0) { memcpy(data, usb.input + usb.position, *size); }
    usb.position += *size;
    if (usb.disconnect_on_read) { usb_connect(false); }
    return ESP_OK;
}

void vTaskDelay(TickType_t ticks) {
    require(ticks == pdMS_TO_TICKS(50), "USB reset must allow the final packet to complete");
    ++usb.delays;
}

static void usb_prepare(void) {
    prepare(NULL, 0, 32);
    memset(&usb, 0, sizeof(usb));
    usb.chunk = 32;
    usb.write_chunk = 512;
    usb_console_init();
}

static void usb_clear_output(void) {
    usb.output_size = 0;
    usb.output[0] = '\0';
    usb.flushes = 0;
}

static void usb_open(void) {
    usb_prepare();
    usb_connect(true);
    usb_console_poll(commands_execute);
    usb_clear_output();
}

static void usb_input(const void *data, size_t size) {
    usb.input = data;
    usb.size = size;
    usb.position = 0;
    do {
        usb_console_poll(commands_execute);
    } while (usb.position < usb.size);
}

static void usb_stream(const char *name, const void *data, size_t size, size_t chunk, const char *expected) {
    usb_open();
    usb.chunk = chunk;
    usb_input(data, size);
    check(name, protocol_equals(usb.output, expected) && fake.output_size == 0 && fake.restart_calls == 0);
}

#define USB_STREAM(name, data, chunk, expected) usb_stream(name, data, sizeof(data) - 1, chunk, expected)

static void usb_cases(void) {
    usb_prepare();
    check("USB initializes driver and CDC exactly once", usb.installs == 1 && usb.cdc_inits == 1);
    check("USB serial number uses the factory identity", strcmp(usb.serial, "FZWIFI-02123456ABCD") == 0);
    usb_console_poll(commands_execute);
    check("closed USB port produces no output or reads", usb.output_size == 0 && usb.reads == 0);
    usb_connect(true);
    check("USB callback never writes or executes commands", usb.output_size == 0 && usb.reads == 0);
    usb_console_poll(commands_execute);
    usb_console_poll(commands_execute);
    check("USB announces registry once when the terminal opens", protocol_equals(usb.output, READY));
    usb_connect(true);
    usb_console_poll(commands_execute);
    check("duplicate DTR event does not repeat the banner", protocol_equals(usb.output, READY));

    USB_STREAM("USB CR/LF/CRLF commands reply only through USB", "show\rshow\nshow\r\n", 32, GREETING GREETING GREETING);
    USB_STREAM("USB one-byte reads preserve partial input", "show\r\n", 1, GREETING);
    USB_STREAM("USB partial input is silent without echo", "sh", 1, "");
    USB_STREAM("USB empty lines are ignored", "\r\n\n", 1, "");
    USB_STREAM("USB backspace and DEL edit input", "shox\bw\rshox\177w\n", 2, GREETING GREETING);
    USB_STREAM("USB unknown commands use the registry", "bad\n", 1, UNKNOWN);
    USB_STREAM("USB invalid reset line cannot reboot", "reset\0\nshow\n", 32, INVALID GREETING);
    USB_STREAM("USB non-ASCII input recovers at the next line", "sh\200ow\nshow\n", 1, INVALID GREETING);
    char boundary[65];
    memset(boundary, 'x', sizeof(boundary));
    boundary[63] = '\n';
    usb_stream("USB accepts 63 characters", boundary, 64, 7, UNKNOWN);
    boundary[63] = 'x';
    boundary[64] = '\n';
    usb_stream("USB rejects 64 characters", boundary, 65, 7, INVALID);

    usb_open();
    uart_console_init();
    prepare("sh", 2, 32);
    fake.idle_next = false;
    uart_console_poll(commands_execute);
    usb_input("res", 3);
    prepare("ow\n", 3, 32);
    fake.idle_next = false;
    uart_console_poll(commands_execute);
    check("UART completes its own partial command while USB is partial", protocol_equals(fake.output, GREETING) && usb.output_size == 0);
    usb_input("how\n", 4);
    check("USB partial input cannot join UART input", protocol_equals(usb.output, UNKNOWN) && protocol_equals(fake.output, GREETING));

    usb_open();
    usb_input("res", 3);
    usb_connect(false);
    usb_connect(true);
    usb_console_poll(commands_execute);
    usb_clear_output();
    usb_input("et\nshow\n", 8);
    check("close/reopen between polls discards partial reset", protocol_equals(usb.output, UNKNOWN GREETING) && fake.restart_calls == 0);

    usb_open();
    usb_input("res", 3);
    usb.connected = false;
    tud_umount_cb();
    usb_console_poll(commands_execute);
    usb_connect(true);
    usb_console_poll(commands_execute);
    usb_clear_output();
    usb_input("et\n", 3);
    check("USB unmount discards partial input without a DTR-close event", protocol_equals(usb.output, UNKNOWN) && fake.restart_calls == 0);

    usb_open();
    usb.disconnect_on_read = true;
    usb_input("reset\n", 6);
    check("disconnect during a read cannot execute the buffered command", usb.output_size == 0 && fake.restart_calls == 0);

    usb_open();
    usb.write_chunk = 2;
    usb_input("show\n", 5);
    check("USB partial FIFO writes preserve the whole response", protocol_equals(usb.output, GREETING));
    usb_open();
    usb.no_progress = true;
    usb_input("show\n", 5);
    check("USB full FIFO cannot hang command processing", usb.flushes == 4 && usb.clears == 4);
    usb_open();
    usb.timeout = true;
    usb_input("show\n", 5);
    check("USB output timeout discards queued data without reboot", usb.clears == 4 && fake.restart_calls == 0);
    prepare("show\n", 5, 32);
    fake.idle_next = false;
    uart_console_init();
    uart_console_poll(commands_execute);
    check("UART still responds after USB timeout", protocol_equals(fake.output, GREETING));
    usb_open();
    usb.disconnect_on_write = true;
    usb_input("show\n", 5);
    check("USB disconnect during reply returns without reboot", usb.output_size == 0 && fake.restart_calls == 0);

    usb_open();
    const int reason = setjmp(stop);
    if (reason == 0) { usb_input("reset\rshow\r", 11); }
    check("USB reset drains acknowledgement and stops remaining commands", reason == BOARD_RESTARTED &&
          usb.reset_order_valid && fake.restart_calls == 1 && fake.output_size == 0 && fake.flush_calls == 0);
}

static bool ends_prompt(const char *text) {
    size_t length = strlen(text);
    return length >= 2 && !strcmp(text + length - 2, "> ");
}
static void prompt_cases(void) {
    wifi_service_shutdown();
    usb_prepare(); usb_connect(true); usb_console_poll(commands_execute);
    check("USB startup ends with exactly one input prompt", !strcmp(usb.output, READY IDLE_GUIDANCE "> "));
    usb_clear_output(); usb_console_poll(commands_execute); usb_console_poll(commands_execute);
    check("idle USB polling never repeats prompt", !usb.output_size);
    usb_input("sh", 2);
    check("prompt does not echo partial user input", !usb.output_size);
    usb_input("ow\r", 3);
    check("reply begins on a clean line and restores prompt", !strcmp(usb.output, "\r\n" GREETING IDLE_GUIDANCE "> "));
    usb_clear_output(); usb_input("\n", 1);
    check("split CRLF does not produce another prompt", !usb.output_size);
    usb_input("\r\n", 2);
    check("blank Enter restores exactly one prompt", !strcmp(usb.output, "\r\n> "));
    usb_clear_output(); usb_input("\1\r\n", 3);
    check("invalid input restores prompt after its error", !strcmp(usb.output, "\r\n" INVALID "> "));

    usb_clear_output(); usb_input("scan\r", 5);
    check("scan start suspends input prompt until completion", !strcmp(usb.output, "\r\nOK scan started\r\nNext: status - check scan progress\r\nNext: stop - cancel the current scan\r\n"));
    fake_scan_complete(); wifi_service_poll(); usb_console_poll(commands_execute);
    check("async scan restores prompt after all AP rows", strstr(usb.output, "type=AP") && ends_prompt(usb.output) && !strstr(usb.output, "> SCAN"));
    fake_deauth_supported = true;
    usb_clear_output(); usb_input("target select 1\r", 16);
    check("selected AP advises client watch and logged capture", strstr(usb.output, "Next: clients watch 30") &&
          strstr(usb.output, "enable PuTTY logging first") && !strstr(usb.output, "capture stream 60 deauth") && ends_prompt(usb.output));
    fake_deauth_supported = false;
    usb_clear_output(); usb_input("target select 1\r", 16);
    check("stock build does not advise unavailable request", strstr(usb.output, "Next: clients watch 30") && !strstr(usb.output, "deauth <client>"));
    usb_clear_output(); usb_input("target set 02:00:00:00:00:01 6\r", 31);
    check("target set uses the same immediately usable guidance", !strcmp(usb.output, "\r\nOK target selected\r\n" TARGET_GUIDANCE "> "));

    usb_clear_output(); usb_input("clients watch 1\r", 16);
    check("client watch withholds prompt while observing", !ends_prompt(usb.output));
    fake_now += 1000000; wifi_service_poll(); usb_console_poll(commands_execute);
    check("client watch restores prompt after its final table and guidance", strstr(usb.output, "reason=timeout") &&
          strstr(usb.output, "OK clients\r\nNext: clients watch 30") && strstr(usb.output, "Next: clients watch 30") && ends_prompt(usb.output));

    usb_clear_output(); usb_input("capture stream 1\r", 17);
    check("stream begins with clean markers and no prompt", strstr(usb.output, "\r\nPCAP BEGIN") && !ends_prompt(usb.output));
    wifi_service_poll(); usb_console_poll(commands_execute);
    check("stream data never gains a prompt prefix", strstr(usb.output, "\r\nPCAP DATA") && !strstr(usb.output, "> ") && !ends_prompt(usb.output));
    fake_now += 1000000; wifi_service_poll(); usb_console_poll(commands_execute);
    check("stream prompt follows END and final status", strstr(usb.output, "PCAP END") && strstr(usb.output, "CAPTURE id=") && ends_prompt(usb.output));
    FILE *fixture = fopen(".tools/test-build/prompt-fixture.log", "wb");
    require(fixture != NULL, "open prompt fixture");
    fputs(usb.output, fixture); fclose(fixture);
    usb_clear_output(); usb_console_poll(commands_execute);
    check("completed stream does not repeat its prompt", !usb.output_size);

    usb_input("res", 3); usb_connect(false); usb_connect(true); usb_clear_output();
    usb_console_poll(commands_execute);
    check("new USB session resets prompt and partial input", !strcmp(usb.output, READY TARGET_GUIDANCE "> "));
    usb_clear_output(); usb_input("et\r", 3);
    check("prompt session cannot carry partial reset forward", !strcmp(usb.output, "\r\n" UNKNOWN TARGET_GUIDANCE "> "));

    uart_console_init(); prepare(NULL, 0, 32);
    uart_console_poll(commands_execute);
    check("UART has its own initial prompt", !strcmp(fake.output, "> "));
    prepare("show\r\n", 6, 32); fake.idle_next = false;
    uart_console_poll(commands_execute);
    check("UART prompt matches USB reply framing", !strcmp(fake.output, "\r\n" GREETING TARGET_GUIDANCE "> "));
    usb_clear_output(); usb_console_poll(commands_execute);
    check("UART activity does not redraw the USB prompt", !usb.output_size);
}

typedef enum {
    LOOP_CLOSE, LOOP_REOPEN, LOOP_UNMOUNT, LOOP_CLOSE_IN_READ, LOOP_CLOSE_IN_WRITE,
    LOOP_CONNECTED, LOOP_UART_OWNER
} loop_event_t;
static struct {
    loop_event_t event;
    unsigned stage, polls, before_tx, before_stops;
} loop_case;

static void loop_uart_read(void) {
    require(++loop_case.polls <= 16, "application loop did not reach the test event");
    if (!loop_case.stage) {
        usb_connect(true);
        if (loop_case.event == LOOP_UART_OWNER) {
            commands_execute("target set 02:00:00:00:00:01 6", uart_console_output());
            commands_execute("capture stream 60 deauth 02:00:00:00:00:02", uart_console_output());
        } else {
            static const char input[] = "target set 02:00:00:00:00:01 6\r"
                                        "capture stream 60 deauth 02:00:00:00:00:02\r";
            usb.input = (const uint8_t *)input;
            usb.size = sizeof(input) - 1;
        }
        loop_case.stage = 1;
        return;
    }
    if (loop_case.stage == 1) {
        if (usb.position != usb.size || !fake_tx_calls) return;
        require(fake_tx_calls == 1, "test needs one completed call with further calls pending");
        loop_case.before_tx = fake_tx_calls;
        loop_case.before_stops = fake_capture_stops;
        fake_now += 100000; // Make the next scheduled call eligible during this iteration.
        usb_clear_output();
        switch (loop_case.event) {
            case LOOP_CLOSE: case LOOP_UART_OWNER: usb_connect(false); break;
            case LOOP_REOPEN: usb_connect(false); usb_connect(true); break;
            case LOOP_UNMOUNT: usb.connected = false; tud_umount_cb(); break;
            case LOOP_CLOSE_IN_READ: usb.disconnect_on_read = true; break;
            case LOOP_CLOSE_IN_WRITE:
                usb.input = (const uint8_t *)"show\r"; usb.size = 5; usb.position = 0;
                usb.disconnect_on_write = true;
                break;
            case LOOP_CONNECTED: break;
        }
        loop_case.stage = 2;
        return;
    }
    longjmp(stop, INPUT_FINISHED); // One full application iteration has handled the event.
}

static void loop_session_cases(void) {
    const struct { loop_event_t event; const char *name; } cases[] = {
        {LOOP_CLOSE, "application cancels USB request before radio work after DTR close"},
        {LOOP_REOPEN, "application cancels old USB request after close/reopen between polls"},
        {LOOP_UNMOUNT, "application cancels USB request before radio work after unmount"},
        {LOOP_CLOSE_IN_READ, "application cancels USB request when disconnect occurs during input"},
        {LOOP_CLOSE_IN_WRITE, "application cancels USB request when disconnect occurs during reply"},
        {LOOP_CONNECTED, "application continues scheduled work for a connected USB owner"},
        {LOOP_UART_OWNER, "USB disconnect leaves a UART-owned request running"},
    };
    for (volatile unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        wifi_service_shutdown();
        prepare(NULL, 0, 32);
        memset(&usb, 0, sizeof(usb)); usb.chunk = 32; usb.write_chunk = 512;
        fake_deauth_supported = true; fake_tx_calls = 0; fake_now += 1000000;
        memset(&loop_case, 0, sizeof(loop_case));
        loop_case.event = cases[i].event;
        fake.on_read = loop_uart_read;
        const int reason = setjmp(stop);
        if (!reason) app_main(); // Exercise production ordering, not a copied polling loop.
        fake.on_read = NULL;
        fake.output_size = 0; fake.output[0] = 0;
        commands_execute("deauth status", uart_console_output());
        commands_execute("capture status", uart_console_output());
        bool survives = cases[i].event == LOOP_CONNECTED || cases[i].event == LOOP_UART_OWNER;
        check(cases[i].name, reason == INPUT_FINISHED && loop_case.stage == 2 &&
              fake_tx_calls == loop_case.before_tx + (survives ? 1u : 0u) &&
              fake_capture_stops == loop_case.before_stops + (survives ? 0u : 1u) &&
              strstr(fake.output, survives ? "state=running" : "state=cancelled reason=disconnect") &&
              strstr(fake.output, survives ? "active=1" : "active=0") &&
              (survives || !strstr(usb.output, "PCAP ")));
    }
    wifi_service_shutdown();
    fake_deauth_supported = false;
}
int main(void) {
    startup_case();
    registry_case();
    STREAM("CR completes a command", "show\r", 32, GREETING);
    STREAM("LF completes a command", "show\n", 32, GREETING);
    STREAM("CRLF executes only once", "show\r\n", 32, GREETING);
    STREAM("one-byte reads preserve commands and CRLF", "show\r\n", 1, GREETING);
    STREAM("two-byte reads and idle gaps preserve input", "show\nshow\n", 2, GREETING GREETING);
    STREAM("multiple commands in one read", "show\rshow\nshow\r\n", 32, GREETING GREETING GREETING);
    STREAM("empty lines are ignored", "\r\n\n\r", 1, "");
    STREAM("idle input produces no repeated output beyond prompt", "", 32, "");
    STREAM("partial command produces no reply or echo", "show", 1, "");
    STREAM("empty lines do not affect next command", "\r\nshow\n", 32, GREETING);
    STREAM("unknown command reports an error", "unknown\r", 32, UNKNOWN);
    STREAM("command names are case sensitive", "Show\r", 32, UNKNOWN);
    STREAM("prefix of command is not accepted", "sho\r", 32, UNKNOWN);
    STREAM("command suffix is not accepted", "showcase\r", 32, UNKNOWN);
    STREAM("leading spaces are not silently removed", " show\r", 32, UNKNOWN);
    STREAM("trailing spaces are not silently removed", "show \r", 32, UNKNOWN);
    STREAM("backspace edits a command", "shox\bw\r", 1, GREETING);
    STREAM("DEL edits a command", "shox\177w\r", 32, GREETING);
    STREAM("backspace on empty input is safe", "\b\177show\r", 1, GREETING);
    STREAM("fully erased input is ignored", "show\b\b\b\b\r", 32, "");
    STREAM("NUL rejects whole line without resetting", "reset\0\rshow\r", 1, INVALID GREETING);
    STREAM("non-ASCII byte rejects whole line", "sh\200ow\nshow\n", 32, INVALID GREETING);
    STREAM("escape byte rejects whole line", "\033reset\nshow\n", 32, INVALID GREETING);
    STREAM("rejected CRLF yields only one error", "\001\r\nshow\r\n", 1, INVALID GREETING);
    STREAM("unknown command does not prevent next command", "bad\rshow\r", 32, UNKNOWN GREETING);
    STREAM("reset suffix is not a reboot", "resetx\r", 32, UNKNOWN);

    char boundary[66];
    memset(boundary, 'x', sizeof(boundary));
    boundary[63] = '\r';
    stream_case("63 characters fit within command capacity", boundary, 64, 32, UNKNOWN, INPUT_FINISHED);
    boundary[63] = 'x';
    boundary[64] = '\r';
    stream_case("64 characters are rejected without truncation", boundary, 65, 32, INVALID, INPUT_FINISHED);

    char overflow[128];
    memset(overflow, 'x', 80);
    memcpy(overflow + 80, "reset\rshow\r", 11);
    stream_case("oversized prefix cannot execute reset suffix", overflow, 91, 7, INVALID GREETING, INPUT_FINISHED);
    memcpy(overflow + 80, "\b\b\rshow\r", 8);
    stream_case("backspace cannot rescue a rejected line", overflow, 88, 1, INVALID GREETING, INPUT_FINISHED);

    stream_case("reset acknowledges and drains before reboot", "reset\r", 6, 1, "restarting\r\n", BOARD_RESTARTED);
    stream_case("reset stops processing remaining buffered commands", "reset\rshow\r", 11, 32, "restarting\r\n", BOARD_RESTARTED);

    usb_cases();
    prompt_cases();
    loop_session_cases();
    printf("\n%u passed, %u failed\n", passed, failed);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
