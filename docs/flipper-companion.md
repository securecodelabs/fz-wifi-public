# Flipper companion workflow

[Overview](../README.md) · [Protocol](protocol.md) · [Testing](testing.md)

The separate [fz-wifi-companion-public](https://github.com/securecodelabs/fz-wifi-companion-public)
application provides the Flipper UI, terminal bridge and SD recorder. The board
firmware provides the radio and classic PCAP stream. Keep both checkouts as
siblings under their public repository names.

Use the companion SDK matching the installed Flipper firmware. The pinned source
targets official firmware 1.5.1 / API 88.2. Follow the companion README for its
setup and build instructions. Private installation history is excluded here.

The app owns the UART while running, so exit Flipper's USB-UART Bridge first.
It stores recordings in `/ext/apps_data/fz_wifi/captures/`. Menu recordings use
PCAPNG; explicit classic PCAP files retain their separate JSON metadata.
Wait for recording to finish, exit the app and copy completed files with qFlipper.

A completed SD recording is already binary PCAPNG/PCAP. It does not go through
the PuTTY log exporter. Readable session logs are separate from binary recordings.
Keep original files when checking a conversion and use synthetic files for public
issues or CI. See [the format contract](pcapng.md).

Host simulations do not prove physical recording reliability. Device disconnects,
SD failures and power loss can leave partial files. Verify behavior on a supported
device before relying on recordings; no new hardware validation was done for this
public source preparation.
