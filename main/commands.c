#include "commands.h" // Declares the shared command entry points.
#include "wifi_service.h" // Owns asynchronous radio jobs and capture sessions.
#include "esp_system.h" // Supplies the board restart operation.
#include "firmware_info.h" // Reports this running image's build identity without touching the radio.
#include <string.h> // Compares command names and copies bounded input.

typedef struct { // Keep names, help, and behavior in one registry.
    const char *name;
    const char *usage;
    void (*handler)(int argc, const char *const *argv, const console_output_t *output);
    bool group;
} command_entry_t;

static void handle_show(int argc, const char *const *argv, const console_output_t *output) {
    (void)argv;
    output->write(argc == 1 ? "hi, world\r\n" : "error: usage: show\r\n");
}
static void handle_reset(int argc, const char *const *argv, const console_output_t *output) {
    (void)argv;
    if (argc != 1) { output->write("error: usage: reset\r\n"); return; }
    wifi_service_shutdown(); // Stop reception before resetting the transport.
    output->write("restarting\r\n");
    output->flush();
    esp_restart();
}
static void handle_help(int argc, const char *const *argv, const console_output_t *output);
static void handle_version(int argc, const char *const *argv, const console_output_t *output) {
    (void)argv;
    if (argc != 1) { output->write("error: usage: version\r\n"); return; }
    firmware_info_write(output);
}
static const command_entry_t command_registry[] = {
    {"show", "show - connection check", handle_show, false},
    {"reset", "reset - discard active jobs and reboot", handle_reset, false},
    {"help", "help [command] - generated command reference", handle_help, false},
    {"status", "status - radio and job state", wifi_service_command, false},
    {"version", "version - firmware revision, Git, profile, ESP-IDF, UTC build and ELF hash", handle_version, false},
    {"wifi", "wifi scan [passive|active] | aps | ap <id>", wifi_service_command, true},
    {"scan", "scan [passive|active] - scan and print readable AP results automatically", wifi_service_command, false},
    {"target", "target select <scan-id> | set <bssid> [channel] | show | clear", wifi_service_command, true},
    {"clients", "clients start [seconds:1..600] - observe in background; poll clients status\r\n"
                "clients watch [seconds:1..600] - observe and print results automatically\r\n"
                "clients status - show progress and saved client count\r\n"
                "clients list - show client numbers, MAC addresses and signal strengths\r\n"
                "clients stop - stop discovery and keep observations\r\n"
                "clients clear - remove saved observations and client numbers when idle\r\n"
                "start/watch default to 30 seconds and replace the previous list\r\n"
                "observations are not proof of association", wifi_service_command, true},
    {"capture", "capture start [seconds:1..600] [unix_seconds] | status | stop | discard\r\n"
                "capture stream [seconds:1..600] [unix_seconds] - enable terminal logging first\r\n"
                "capture stream <seconds> deauth <client> [unix_seconds] - capture and one request\r\n"
                "client = MAC or number from clients list for the selected AP\r\n"
                "capture read <id> <sequence> | ack <id> <sequence> | close <id>", wifi_service_command, true},
    {"stop", "stop - cancel scan, client discovery, deauth and capture; retain pending stream data", wifi_service_command, false},
    {"audit", "audit - report selected AP configuration; not proof of a vulnerability", wifi_service_command, false},
    {"deauth", "deauth status | stop | once <capture-id> <client> <request-id>\r\n"
               "deauth once <client> - one request in your current terminal stream\r\n"
               "client = MAC or number from clients list for the selected AP\r\n"
               "One burst per capture: 6 frames, 100 ms spacing, 2 s deadline; wifi build required", wifi_service_command, true},
};
static const size_t command_count = sizeof(command_registry) / sizeof(command_registry[0]);
static void write_command_names(const console_output_t *output, const char *separator) {
    for (size_t index = 0; index < command_count; ++index) {
        if (index) output->write(separator);
        output->write(command_registry[index].name);
    }
}
void commands_print_ready(const console_output_t *output) {
    output->write("ready: ");
    write_command_names(output, ", ");
    output->write("\r\n");
    wifi_service_suggest(output); // Also guide the fresh connection after a reset.
}
static void handle_help(int argc, const char *const *argv, const console_output_t *output) {
    if (argc > 2) { output->write("error: usage: help [command]\r\n"); return; }
    for (size_t i = 0; i < command_count; ++i) {
        if (argc == 1 || !strcmp(argv[1], command_registry[i].name)) {
            output->write(command_registry[i].usage);
            output->write("\r\n");
            if (argc == 2) return;
        }
    }
    if (argc == 2) output->write("error: unknown help topic\r\n");
}
void commands_execute(const char *command, const console_output_t *output) {
    char text[64]; // Preserve the line parser's existing maximum of 63 characters.
    size_t length = strlen(command);
    const char *argv[6];
    int argc = 0;
    if (!length || length >= sizeof(text) || command[0] == ' ' || command[length - 1] == ' ') goto unknown;
    memcpy(text, command, length + 1);
    argv[argc++] = text;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] != ' ') continue;
        if (i + 1 == length || text[i + 1] == ' ' || argc == 6) goto unknown;
        text[i] = '\0';
        argv[argc++] = text + i + 1;
    }
    for (size_t i = 0; i < command_count; ++i) {
        if (!strcmp(argv[0], command_registry[i].name)) {
            if ((argc == 1 && command_registry[i].group) ||
                (argc == 2 && (!strcmp(argv[1], "--help") ||
                 (command_registry[i].group && !strcmp(argv[1], "help"))))) {
                output->write(command_registry[i].usage);
                output->write("\r\n");
                wifi_service_suggest(output);
                return;
            }
            command_registry[i].handler(argc, argv, output);
            wifi_service_suggest(output);
            return;
        }
    }
unknown:
    output->write("error: unknown command; use ");
    write_command_names(output, " or ");
    output->write("\r\n");
    wifi_service_suggest(output);
}
