# Getting started

Hotspotter targets the **LILYGO T-Deck Plus / ESP32-S3** and uses ESP-IDF 6.1 for CI/release builds.

Before changing source, read:

- [README](../README.md) for the current product/documentation map;
- [Architecture](ARCHITECTURE.md) for shared service/platform contracts;
- [Characterization policy](CHARACTERIZATION.md) for domain behavior;
- the relevant page under [apps](apps/) for user-facing behavior;
- [Serial control](SERIAL_CONTROL.md) for driving a connected device from the host;
- [Coding style](CODING_STYLE.md) for required source/documentation conventions; and
- [Roadmap](ROADMAP.md) for unfinished work rather than inferring intended behavior from current-state docs.

## ESP-IDF

Use ESP-IDF 6.1 to match CI and release builds (`espressif/idf:release-v6.1`). The project's component manifest pulls cJSON, LittleFS and LVGL 9.2 from the ESP Component Registry on the first build; `dependencies.lock` pins them.

### Windows

Install ESP-IDF 6.1 with the ESP-IDF Installation Manager (EIM), which puts it in a folder such as `C:\esp\v6.1\esp-idf` together with its tools and Python environment. Open the **ESP-IDF 6.1 PowerShell** (or CMD) shortcut it creates, or activate the environment in an existing PowerShell with the activation script EIM prints. Then check:

~~~powershell
idf.py --version
~~~

Install LLVM 18 for `clang-format` (for example from the LLVM releases page) and make sure `clang-format --version` reports 18.

### Fedora

~~~sh
sudo dnf install \
    git wget flex bison gperf python3 python3-pip \
    cmake ninja-build ccache libffi-devel openssl-devel \
    dfu-util libusb1-devel clang18-tools-extra
~~~

~~~sh
mkdir -p ~/esp
cd ~/esp
git clone --recursive -b release/v6.1 https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s3
~~~

Activate it with:

~~~sh
. ~/esp/esp-idf/export.sh
~~~

## Clone and build

~~~sh
git clone https://github.com/netsurf916/Hotspotter.git
cd Hotspotter
idf.py set-target esp32s3
idf.py build
~~~

`sdkconfig.defaults` holds every project setting (PSRAM, partition table, TLS, Wi-Fi/lwIP buffers, LVGL, FreeRTOS tick, main stack, serial control). Change settings there rather than only in a local `sdkconfig`; after editing it, delete `sdkconfig` or run `idf.py reconfigure` so the new defaults apply.

## Flashing

Connect the T-Deck Plus over USB. It appears as one USB Serial/JTAG device: a `COMn` port on Windows (Device Manager → Ports, for example `COM5`), `/dev/ttyACM0` on Linux.

~~~sh
idf.py -p COM5 flash monitor
~~~

Leave the monitor with `Ctrl+]`. If the port is busy, close any other program that holds it, such as a running `serial_control.py`. If the board does not enter the bootloader, hold the trackball center button while pressing reset, then flash again.

The first boot with a new SD card erases and formats it as an encrypted volume (a plaintext Hotspotter card keeps its history). Use a card that holds nothing else you need. A full flash erase (`idf.py erase-flash`) also deletes the SD card keys, so the card is formatted again on the next boot.

## Serial control quickstart

With the device connected and no monitor open:

~~~sh
python tools/serial_control.py --port COM5 help status
python tools/serial_control.py --port COM5 --screenshot shot.png --scale 2 "view 2" sleep:1 screen
~~~

The first command lists every command and prints the device state; the second shows the Hotspots view and saves a doubled-size PNG of the screen. Commands can also be typed into `idf.py monitor`. The script needs pyserial, which the ESP-IDF Python environment includes; outside it, run `pip install pyserial`. See [Serial control](SERIAL_CONTROL.md) for the command set and recipes.

`tools/pcapng_check.py` validates the start of a capture segment read with `sd hex`, or a `.pcapng` file given as an argument.

## Formatting

Hotspotter uses deterministic clang-format 18 formatting. Pull-request and main-branch CI run the full-tree formatting audit, packaging tests, and ESP-IDF 6.1 build for eligible non-draft firmware runs.

Run locally:

~~~sh
python3 tools/check_format.py --all
idf.py build
~~~

Do not manually approximate formatter output. All text files use LF line endings (`.editorconfig`); on Windows, configure the editor and Git so files are not checked out or saved with CRLF.

## Generated IEEE identity data

The compiled IEEE MA-L, MA-M, MA-S, and legacy IAB identity tables are committed so normal builds do not depend on network access. Refresh them only when intentionally updating the source registry data:

~~~sh
python3 tools/update_oui.py
~~~

The generated files under `main/services/wireless/` should not be edited manually.

## Hardware assumptions

Target hardware:

- LILYGO T-Deck Plus;
- ESP32-S3 with 16 MB flash;
- 320x240 display;
- touchscreen;
- keyboard;
- five-way trackball, with a two-second center hold for the global input lock;
- GPS;
- Wi-Fi hardware; the ESP32-S3 BLE capability is present but intentionally outside the current Hotspotter product scope;
- SX1262 915 MHz LoRa radio, used as a passive receiver (see [LoRa](apps/LORA.md));
- SD storage;
- USB Serial/JTAG for flashing, console and serial control;
- external PSRAM.

The BSP owns exact pins, buses, controllers, and board-specific details.

## Current implementation

The BSP, display/input, LVGL UI shell and views, GPS/time foundation, passive Wi-Fi scanner, PSRAM-backed AP model, characterization scheduler, association/DHCP/HTTPS viability probe, profile/credential flow, encrypted SD volume, JSONL history, sightings and breadcrumb journals, background packet capture, Home presence, RFScoutWeb upload, serial control, and OTA delivery path are implemented.

User-facing details live in [Nearby](apps/NEARBY.md), [Hotspots](apps/HOTSPOTS.md), [Capture](apps/CAPTURE.md), [LoRa](apps/LORA.md), [Sync](apps/SYNC.md), and [System](apps/SYSTEM.md) (with [Firmware updates](apps/UPDATES.md)). Unfinished behavior and validation work are tracked only in [ROADMAP.md](ROADMAP.md).

## Security during development

- Do not commit test credentials or upload tokens.
- Do not print credentials or tokens in serial logs or replies.
- Prefer private/test APs you own or have permission to use for active-characterization development.
- Captures and breadcrumbs record other people's traffic metadata and your location; handle test cards and uploaded data accordingly.
- Keep outbound probe and upload targets explicit and known-purpose.
- Do not add host/subnet enumeration as a debugging shortcut.
