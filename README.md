# Hotspotter

Hotspotter is a travel-oriented Wi-Fi characterization tool for the **LILYGO T-Deck Plus / ESP32-S3**. It passively observes nearby Wi-Fi access points, selectively characterizes networks the device can legitimately join, preserves useful successful results, and presents current and historical connectivity information on the T-Deck. While it scans, it also records the 802.11 frames it hears, a GPS track, and where eligible networks were heard, on an encrypted SD card, and uploads them to an RFScoutWeb server, automatically when it reaches a Home network.

Hotspotter is intentionally narrow in scope. It does not scan LAN hosts, enumerate subnets, or probe unrelated local services. Packet capture is receive-only.

## Documentation map

This README is the main anchor for **what Hotspotter contains today**. Detailed current behavior is split only where a focused page is useful; future design and priorities belong in the roadmap.

| Area | Document | Purpose |
| --- | --- | --- |
| Product | **README.md** | Current supported hardware, primary surfaces, major behavior, and navigation |
| Development | [Getting started](docs/GETTING_STARTED.md) | Development environment, build/flash workflow, serial-control quickstart, and contributor ramp-up |
| Development policy | [Coding style](docs/CODING_STYLE.md) | Required source, formatting, module-boundary, memory, persistence, UI/input, and documentation conventions |
| Platform | [Architecture](docs/ARCHITECTURE.md) | Implemented service boundaries, memory, storage and encryption, UI shell and input, capture, upload and Home, connectivity, and OTA invariants |
| Domain | [Characterization policy](docs/CHARACTERIZATION.md) | Implemented eligibility, observation-session, status, retry, recharacterization, and persistence semantics |
| Testing | [Serial control](docs/SERIAL_CONTROL.md) | USB command set, replies, screen capture, and test recipes |
| Applications | [Nearby](docs/apps/NEARBY.md), [Hotspots](docs/apps/HOTSPOTS.md), [Capture](docs/apps/CAPTURE.md), [Sync](docs/apps/SYNC.md), [System](docs/apps/SYSTEM.md) ([Firmware updates](docs/apps/UPDATES.md)) | Implemented user-facing behavior, controls, data interpretation, and current limitations |
| Planning | [Roadmap](docs/ROADMAP.md) | **Authoritative future planning**, unfinished work, and open design questions |
| Operations | [Firmware releases](docs/operations/RELEASING.md) | Candidate, release, browser-flasher, OTA-catalog, and publication runbook |
| Contribution | [Contributing](CONTRIBUTING.md) | Change checklist and architectural expectations |

The boundary is intentional: **README/app/domain/architecture pages describe current implementation; ROADMAP describes intended work.** Git history and pull requests remain the implementation history.

## Primary surfaces

Hotspotter has an LVGL touch interface with a status bar, a bottom dock of five views, and detail pages that open over the dock and close with Back:

1. **Nearby** — nearby named networks grouped by SSID/security, with status, signal, activity, saved-password and Home markers; a network page with password entry, **Check**, **Set Home** and its access points; a per-AP page with **Recheck this access point** and the last verified network details.
2. **Hotspots** — read-only durable green/yellow characterization history from SD, grouped by SSID/security and sorted by the nearest known BSSID, with per-BSSID evidence drill-down and type-to-filter.
3. **Capture** — background packet capture state, frame rate and channel charts, segment storage, and capture settings.
4. **Sync** — RFScoutWeb enrollment and upload, Home networks with automatic upload on arrival, the choice of what to send, and the server address.
5. **System** — device, battery, GPS, clock and encrypted SD status; firmware updates; display and list settings; touch calibration; SD erase and re-key.

Touch, trackball and keyboard all work. Trackball up/down moves the focus, left/right switches views or adjusts a setting, a click selects, and a longer press goes back. Keys `1`-`5` switch views. Holding the trackball for two seconds toggles a global input lock. See the linked app pages in the [documentation map](#documentation-map) for exact current behavior and limitations.

## Characterization model

Active characterization is permitted only for:

- open networks; or
- secured networks with a matching user-supplied profile.

The current characterization sequence performs association/authentication, DHCP, and one certificate-validated HTTPS viability request. HTTP 200 produces **green**. A successful join/DHCP followed by a failed verified HTTPS viability request produces **yellow**. APs without a usable successful result remain **red/uncharacterized**.

Automatic characterization is signal-driven. Eligible observed BSSIDs enter automatic characterization at **-80 dBm or stronger**; after a failed automatic attempt, the same BSSID is retried in the current observation session only after RSSI improves by at least **4 dB** from the previous failed-attempt level. Successful green/yellow characterization ends automatic retries for that session.

Passive scans target **200 ms per channel**. A 14-channel sweep defines a **2.8-second nominal scheduling window**: after each scan, Hotspotter spends up to that nominal window starting strongest eligible characterization work. The window limits only when new automatic attempts may start; an attempt already running when it expires is allowed to finish or reach its own workflow timeouts (15 seconds for association/DHCP, 10 seconds for the HTTPS check), then scanning resumes. Two consecutive missed completed scans are tolerated; the third ends the observation session. **Check** and **Recheck this access point** are explicit user-triggered paths and bypass the automatic RSSI gates while preserving ordinary eligibility.

A failed later attempt does not erase an already validated green/yellow result. Failed-attempt summaries are not currently retained as a separate model.

See [Characterization policy](docs/CHARACTERIZATION.md) for the domain contract.

## Field data and upload

- **Packet capture.** Every management, data and control frame the radio hears during passive scans is written to size-capped PCAPNG segments with Radiotap headers and a Kismet GPS option per packet, the layout RFScout Wardriving uses. Capture pauses while the station is joined to a network, and optionally at Home. See [Capture](docs/apps/CAPTURE.md).
- **Journals.** A GPS breadcrumb track (one file per day, sampled faster as speed rises) and a sightings journal of eligible access points (a new sample after 50 m of movement).
- **RFScoutWeb sync.** A knock-and-approve enrollment identified by a token fingerprint, then schema 3 records from the history, sightings, track and logs, and closed capture segments confirmed by SHA-256. Every source resumes from its own cursor on the card. Failed attempts are retried, up to 8 attempts. See [Sync](docs/apps/SYNC.md).
- **Home networks.** A network marked as Home is detected from its access points (or its name within 300 m by GPS); on each arrival Hotspotter joins it, checks that the gateway matches, and uploads once.

## Persistence and identity

The SD card is an AES-256-CBC-ESSIV encrypted volume whose keys stay in the device's internal flash. A card without this device's header is erased and formatted; a plaintext Hotspotter card keeps its characterization history across the conversion. Removing the card to read it in a PC does not work by design; use [serial control](docs/SERIAL_CONTROL.md) or an upload.

Durable successful characterization history is stored on the card as append-only JSON Lines and replayed into a PSRAM-backed runtime index. The current journal records BSSID/SSID/security identity, validated status/time, successful-characterization count, latest successful RSSI, network-configuration epochs, Cloudflare-reported public egress metadata when available, and aggregate location samples from successful characterizations.

Credentials, user-added network profiles, Home networks, the upload token, the SD keys and settings are stored separately in internal LittleFS. Secrets are not written to the SD card or logs.

Hidden SSIDs are retained internally but are not actionable in the Nearby list unless an authoritative AP-originated probe response exposes the SSID for the matching BSSID. Client probe requests alone are not treated as authoritative identity evidence.

Access-point rows and pages use compiled IEEE MA-L, MA-M, MA-S, and legacy IAB data for manufacturer lookup.

## Platform overview

Hotspotter currently targets one hardware profile: **LILYGO T-Deck Plus / ESP32-S3**, with a 320x240 display, GT911 touch, physical keyboard, five-way trackball with center-hold input lock, GPS, Wi-Fi, SD storage, battery telemetry, USB Serial/JTAG, and external PSRAM.

Board-specific physical facts stay behind the BSP. Product code consumes semantic services for Wi-Fi, GPS/time, display/input, storage, profiles, connectivity, characterization, capture, journals, Home, upload, updates, serial control and memory instead of configuring hardware directly. The UI is LVGL 9, rendered into the display service's framebuffer.

Large/growable retained working sets, LVGL objects, TLS and most Wi-Fi/lwIP buffers use PSRAM. Internal RAM remains reserved for stacks, RTOS/driver state, DMA/peripheral-constrained buffers, and small fixed/latency-sensitive state.

## Build and flashing

Hotspotter targets ESP32-S3 with **ESP-IDF 6.1** and enforces **clang-format 18**.

~~~sh
idf.py set-target esp32s3
idf.py build
idf.py -p COM5 flash monitor
~~~

With the device connected, `python tools/serial_control.py --port COM5 status` checks it over USB.

For complete setup, generated IEEE-data workflow, formatting commands, and development guidance, see [Getting started](docs/GETTING_STARTED.md). Contributors should also read [Coding style](docs/CODING_STYLE.md).

## Releases and OTA

Ready-for-review pull requests and `main` can produce short-lived candidate bundles. Durable releases use SemVer `vX.Y.Z` tags and are prepared deliberately. GitHub Pages hosts both the browser flasher and the bounded on-device OTA catalog.

The OTA installer streams an application image into the inactive A/B slot, verifies expected size and SHA-256, validates embedded application identity, re-reads flash and verifies the stored bytes, then selects the new slot for boot. ESP-IDF rollback remains active until mandatory startup initialization succeeds and Hotspotter confirms the image.

See [Firmware releases](docs/operations/RELEASING.md) for the operational workflow.

## License

MIT
