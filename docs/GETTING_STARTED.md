# Getting started

Hotspotter targets the **LILYGO T-Deck Plus / ESP32-S3** and uses ESP-IDF 6.1 for CI/release builds.

Before changing source, read:

- [README](../README.md) for the current product/documentation map;
- [Architecture](ARCHITECTURE.md) for shared service/platform contracts;
- [Characterization policy](CHARACTERIZATION.md) for domain behavior;
- the relevant page under [apps](apps/) for user-facing behavior;
- [Coding style](CODING_STYLE.md) for required source/documentation conventions; and
- [Roadmap](ROADMAP.md) for unfinished work rather than inferring intended behavior from current-state docs.

## Fedora host packages

~~~sh
sudo dnf install \
    git wget flex bison gperf python3 python3-pip \
    cmake ninja-build ccache libffi-devel openssl-devel \
    dfu-util libusb1-devel clang18-tools-extra
~~~

## ESP-IDF

Use ESP-IDF 6.1 to match CI and release builds.

~~~sh
mkdir -p ~/esp
cd ~/esp
git clone --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s3
~~~

Activate it with:

~~~sh
. ~/esp/esp-idf/export.sh
~~~

## Clone

~~~sh
git clone https://github.com/netsurf916/Hotspotter.git
cd Hotspotter
~~~

The normal local flow is:

~~~sh
idf.py set-target esp32s3
idf.py build
idf.py flash monitor
~~~

## Formatting

Hotspotter uses deterministic clang-format 18 formatting. Pull-request and main-branch CI run the full-tree formatting audit, packaging tests, and ESP-IDF 6.1 build for eligible non-draft firmware runs.

Run locally:

~~~sh
python3 tools/check_format.py --all
idf.py build
~~~

Do not manually approximate formatter output.

## Generated IEEE identity data

The compiled IEEE MA-L, MA-M, MA-S, and legacy IAB identity tables are committed so normal builds do not depend on network access. Refresh them only when intentionally updating the source registry data:

~~~sh
python3 tools/update_oui.py
~~~

The generated files under `main/services/wireless/` should not be edited manually.

## Hardware assumptions

Target hardware:

- LILYGO T-Deck Plus;
- ESP32-S3;
- 320x240 display;
- touchscreen;
- keyboard;
- trackball up/down scrolling plus a two-second center hold for the global input lock;
- GPS;
- Wi-Fi hardware; the ESP32-S3 BLE capability is present but intentionally outside the current Hotspotter product scope;
- LoRa/Meshtastic-capable radio present but outside the current Hotspotter product scope;
- SD storage;
- external PSRAM.

The BSP owns exact pins, buses, controllers, and board-specific details.

## Current implementation

The BSP, display/input, GPS/time foundation, passive Wi-Fi scanner, PSRAM-backed AP model, characterization scheduler, association/DHCP/HTTPS viability probe, profile/credential flow, JSONL history, OTA delivery path, and primary UI are implemented.

User-facing details live in [Live](apps/WIFI.md), [Hotspots](apps/HOTSPOTS.md), [Updates](apps/UPDATES.md), and [System](apps/SYSTEM.md). Unfinished behavior and validation work are tracked only in [ROADMAP.md](ROADMAP.md).

## Security during development

- Do not commit test credentials.
- Do not print credentials in serial logs.
- Prefer private/test APs you own or have permission to use for active-characterization development.
- Keep outbound probe targets explicit and known-purpose.
- Do not add host/subnet enumeration as a debugging shortcut.
