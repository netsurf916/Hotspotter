# Getting started

Hotspotter targets the **LILYGO T-Deck Plus / ESP32-S3** and is expected to use ESP-IDF 6.x.

The repository begins documentation-first. Build/flash commands below describe the intended toolchain and should be updated when the first firmware skeleton pins an exact ESP-IDF release.

Before changing source, read:

- [Architecture](ARCHITECTURE.md)
- [Characterization policy](CHARACTERIZATION.md)
- [Coding style](CODING_STYLE.md)

## Fedora host packages

~~~sh
sudo dnf install \
    git wget flex bison gperf python3 python3-pip \
    cmake ninja-build ccache libffi-devel openssl-devel \
    dfu-util libusb1-devel clang18-tools-extra
~~~

## ESP-IDF

Until Hotspotter pins an exact release, use a current ESP-IDF 6.x installation suitable for ESP32-S3.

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

Once the firmware skeleton exists, the expected flow is:

~~~sh
idf.py set-target esp32s3
idf.py build
idf.py flash monitor
~~~

## Formatting

Hotspotter uses the same deterministic clang-format 18 policy as RFScout. Pull-request and main-branch CI run the full-tree formatting audit. The ESP-IDF build job becomes active once the firmware skeleton is present.

Run locally:

~~~sh
python3 tools/check_format.py --all
idf.py build
~~~

Do not manually approximate formatter output.

## Hardware assumptions

Initial target:

- LILYGO T-Deck Plus;
- ESP32-S3;
- 320x240 display;
- touchscreen;
- keyboard;
- trackball/select hardware retained as a supported input path;
- GPS;
- Wi-Fi/BLE hardware;
- LoRa/Meshtastic-capable radio present but outside initial characterization scope;
- SD storage;
- external PSRAM.

The BSP owns exact pins, buses, controllers, and board-specific details.

## Initial bring-up order

1. minimal ESP-IDF/T-Deck BSP skeleton;
2. display + normalized input;
3. GPS/time;
4. passive Wi-Fi scanner;
5. in-memory AP/network model;
6. characterization engine + scheduler;
7. station association/DHCP/basic probes;
8. UI list/status/detail interactions;
9. profile/credential input;
10. SD + SQLite history;
11. observation-session/geographic aggregation;
12. hardening, traffic budgeting, and recovery.

See [ROADMAP.md](ROADMAP.md) for authoritative planning.

## Security during development

- Do not commit test credentials.
- Do not print credentials in serial logs.
- Prefer private/test APs you own or have permission to use for active-characterization development.
- Keep outbound probe targets explicit and known-purpose.
- Do not add host/subnet enumeration as a debugging shortcut.
