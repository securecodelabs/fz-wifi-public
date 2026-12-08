# Third-party notices

Original project code is licensed under Apache-2.0. SDKs, tools and libraries
retain their own copyright and license terms. No SDK, compiler or vendor binary
is included in this source snapshot.

The build pins Espressif32 6.10.0 and ESP-IDF 5.4.0. ESP-IDF is principally
Apache-2.0, with component-specific terms; see its
[license](https://github.com/espressif/esp-idf/blob/v5.4/LICENSE) and component
notices in the downloaded SDK. `dependencies.lock` pins `esp_tinyusb` 1.7.6~2
(Apache-2.0) and `tinyusb` 0.21.0~2 (MIT, copyright hathach). Their supplied
license texts are retained under [third_party/licenses](third_party/licenses).

Build-time Python packages are listed in `requirements-build.txt`; CI tools are
pinned separately in `.github/`. They are downloaded separately, not vendored.
The optional adapter uses the pinned SDK's Wi-Fi libraries. This project's
Apache-2.0 license does not replace those libraries' upstream terms.

Before a future binary release, retain all notices applicable to the exact SDK
components and toolchain runtime linked into that build. Source preparation is
not a completed review of a future binary distribution.

Test packets and network identifiers in host fixtures are synthetic. Real
captures and operational logs are not part of this source distribution.
