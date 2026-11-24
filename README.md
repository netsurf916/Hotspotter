# Hotspotter

Hotspotter is a travel-oriented Wi-Fi characterization tool for the **LILYGO T-Deck Plus / ESP32-S3**. It passively observes nearby Wi-Fi access points, selectively characterizes networks the device can legitimately join, preserves useful successful results, and presents current and historical connectivity information on the T-Deck. It also listens passively to 915 MHz LoRa (Meshtastic and LoRaWAN) with the T-Deck's SX1262. While it scans, it also records the 802.11 frames it hears, a GPS track, and where eligible networks were heard, on an encrypted SD card, and uploads them to an RFScoutWeb server, automatically when it reaches a Home network.

Hotspotter is intentionally narrow in scope. It does not scan LAN hosts, enumerate subnets, or probe unrelated local services. Packet capture and the LoRa scanner are receive-only.

<table>
  <tr>
    <td align="center"><img src="docs/assets/screens/nearby.png" width="260" alt="Nearby: networks in range with status, signal and Home markers"><br><a href="docs/apps/NEARBY.md">Nearby</a></td>
    <td align="center"><img src="docs/assets/screens/hotspots.png" width="260" alt="Hotspots: verified networks from the SD history, nearest first, with a filter"><br><a href="docs/apps/HOTSPOTS.md">Hotspots</a></td>
    <td align="center"><img src="docs/assets/screens/capture.png" width="260" alt="Capture: state, frame counters and the frames-per-second chart"><br><a href="docs/apps/CAPTURE.md">Capture</a></td>
  </tr>
  <tr>
    <td align="center"><img src="docs/assets/screens/lora.png" width="260" alt="LoRa: listening on Meshtastic LongFast with packet, node, decoded and noise tiles"><br><a href="docs/apps/LORA.md">LoRa</a></td>
    <td align="center"><img src="docs/assets/screens/sync.png" width="260" alt="Sync: RFScoutWeb enrollment and the result of the last upload"><br><a href="docs/apps/SYNC.md">Sync</a></td>
    <td align="center"><img src="docs/assets/screens/system.png" width="260" alt="System: encrypted SD card status and the settings pages"><br><a href="docs/apps/SYSTEM.md">System</a></td>
  </tr>
  <tr>
    <td align="center"><img src="docs/assets/screens/lora-node.png" width="260" alt="A Meshtastic node page with name, hardware, role, hops and signal"><br><a href="docs/apps/LORA.md#node-page">LoRa node</a></td>
    <td align="center"><img src="docs/assets/screens/lora-band.png" width="260" alt="Band scan: noise per 250 kHz across 902-928 MHz"><br><a href="docs/apps/LORA.md#band-scan">Band scan</a></td>
    <td align="center"><img src="docs/assets/screens/updates.png" width="260" alt="Firmware updates page with Check for update, Install update and Browse builds"><br><a href="docs/apps/UPDATES.md">Firmware updates</a></td>
  </tr>
</table>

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
| Applications | [Nearby](docs/apps/NEARBY.md), [Hotspots](docs/apps/HOTSPOTS.md), [Capture](docs/apps/CAPTURE.md), [LoRa](docs/apps/LORA.md), [Sync](docs/apps/SYNC.md), [System](docs/apps/SYSTEM.md) ([Firmware updates](docs/apps/UPDATES.md)) | Implemented user-facing behavior, controls, data interpretation, and current limitations |
| Planning | [Roadmap](docs/ROADMAP.md) | **Authoritative future planning**, unfinished work, and open design questions |
| Operations | [Firmware releases](docs/operations/RELEASING.md) | Candidate, release, browser-flasher, OTA-catalog, and publication runbook |
| Contribution | [Contributing](CONTRIBUTING.md) | Change checklist and architectural expectations |

The boundary is intentional: **README/app/domain/architecture pages describe current implementation; ROADMAP describes intended work.** Git history and pull requests remain the implementation history.

## Primary surfaces

Hotspotter has an LVGL touch interface with a status bar, a bottom dock of six views, and detail pages that open over the dock and close with Back:

1. **Nearby** — nearby named networks grouped by SSID/security, with status, signal, activity, saved-password and Home markers; a network page with its saved passwords (several per name, each learning the access points it joins, with **Try**), **Check**, **Set Home** and its access points; a per-AP page with its password state, the last attempt, **Recheck this access point** and the last verified network details.
2. **Hotspots** — durable green/yellow characterization history from SD, grouped by SSID/security and sorted by the nearest known BSSID, with per-BSSID evidence drill-down, a camera-hint tag, **Set as Home**, loading progress and type-to-filter.
3. **Capture** — background packet capture state, frame rate and channel charts, segment storage, and capture settings.
4. **LoRa** — the passive 915 MHz scanner: what the radio is tuned to, packet, node and noise counters, a packets-per-minute chart, and every Meshtastic node or LoRaWAN device heard, with a node page (names, hardware, hops, signal, reported position, telemetry); listen plans, recent packets and a band scan.
5. **Sync** — RFScoutWeb enrollment and upload, Home networks with automatic upload on arrival, the choice of what to send, and the server address.
6. **System** — device, battery, GPS, clock and encrypted SD status; firmware updates; saved passwords; checking settings and history maintenance; display and list settings; touch calibration; SD erase and re-key.

Touch, trackball and keyboard all work. Trackball up/down moves the focus (and scrolls once the focus cannot move further), left/right switches views or adjusts a setting, a click selects, and a longer press goes back. Keys `1`-`6` switch views. Holding the trackball for two seconds toggles a global input lock. See the linked app pages in the [documentation map](#documentation-map) for exact current behavior and limitations.

## Characterization model

Active characterization is permitted only for:

- open networks; or
- WEP, WPA, WPA2 and WPA3 personal networks for which a saved password can be chosen: one that has joined this access point before, or the only one with evidence here (an access point it joined heard nearby, or a GPS fix near where one was recorded; a lone password that has not joined anything yet also counts). 802.1X enterprise networks are not supported.

The current characterization sequence joins with a fresh random MAC address, completes DHCP, makes one observational NTP query, and sends one certificate-validated HTTPS viability request. HTTP 200 produces **green**. A successful join/DHCP followed by a failed verified HTTPS viability request produces **yellow**; Hotspotter then asks the network's gateway once for its HTTP headers, as an experimental hint that the gateway is a camera. APs without a usable successful result remain **red/uncharacterized**. A secured check that succeeds teaches the saved password that access point.

Automatic characterization is signal-driven, can be turned off, and waits until the history on the card has been read. Eligible observed BSSIDs enter automatic characterization at **-80 dBm or stronger**; after a failed automatic attempt, the same BSSID is retried in the current observation session only after RSSI improves by at least **4 dB** from the previous failed-attempt level. Successful green/yellow characterization ends automatic retries for that session.

Passive scans target **200 ms per channel**. A 14-channel sweep defines a **2.8-second nominal scheduling window**: after each scan, Hotspotter spends up to that nominal window starting strongest eligible characterization work. The window limits only when new automatic attempts may start; an attempt already running when it expires is allowed to finish or reach its own workflow timeouts (15 seconds for association/DHCP, 10 seconds for the HTTPS check), then scanning resumes. Two consecutive missed completed scans are tolerated; the third ends the observation session. **Check** and **Recheck this access point** are explicit user-triggered paths and bypass the automatic RSSI gates while preserving ordinary eligibility.

A failed later attempt does not erase an already validated green/yellow result. The latest attempt's outcome is kept in memory and shown on the access-point page; failed attempts are not persisted.

See [Characterization policy](docs/CHARACTERIZATION.md) for the domain contract.

## Field data and upload

- **Packet capture.** Every management, data and control frame the radio hears during passive scans is written to size-capped PCAPNG segments with Radiotap headers and a Kismet GPS option per packet, the layout RFScout Wardriving uses. Capture pauses while the station is joined to a network, and optionally at Home. See [Capture](docs/apps/CAPTURE.md).
- **Journals.** A GPS breadcrumb track (one file per day, sampled faster as speed rises; the oldest days are deleted while the card has less than 256 MB free) and a sightings journal of eligible access points (a new sample after 50 m of movement).
- **LoRa journal.** Every LoRa packet heard, with the observer's position, signal and what could be decoded (never text message contents), in `/sdcard/lora`, uploaded with the rest. See [LoRa](docs/apps/LORA.md).
- **RFScoutWeb sync.** A knock-and-approve enrollment identified by a token fingerprint, then schema 3 records from the history, sightings, track, gateway probe reports and logs, and closed capture segments confirmed by SHA-256. Every source resumes from its own cursor on the card. Failed attempts are retried, up to 8 attempts. See [Sync](docs/apps/SYNC.md).
- **Home networks.** A network marked as Home is detected from its access points (or its name within 300 m by GPS); on each arrival Hotspotter joins it with the device's own MAC address, checks that the gateway matches, and uploads once, unless an upload already succeeded during the visit.

## Persistence and identity

The SD card is an AES-256-CBC-ESSIV encrypted volume whose keys stay in the device's internal flash. A card without this device's header is erased and formatted; a plaintext Hotspotter card keeps its characterization history across the conversion. Removing the card to read it in a PC does not work by design; use [serial control](docs/SERIAL_CONTROL.md) or an upload.

Durable successful characterization history is stored on the card in RFScout's Hotspots format, a segmented JSON Lines journal of characterization, location and summary records, replayed in the background into a PSRAM-backed runtime index and compacted when it grows. It keeps one identity per BSSID and network configuration: validated status/time, successful-characterization count, latest successful RSSI, gateway, netmask, DNS and gateway MAC, Cloudflare-reported public egress metadata when available, NTP and camera-hint evidence, and location bounds. The client IP address is not stored. The single-file journal of earlier firmware is migrated once.

Saved passwords (with the access points each has joined), Home networks, the upload token, the SD keys and settings are stored separately in internal LittleFS. Secrets are not written to the SD card or logs.

Hidden SSIDs are retained internally but are not actionable in the Nearby list unless an authoritative AP-originated probe response exposes the SSID for the matching BSSID. Client probe requests alone are not treated as authoritative identity evidence.

Access-point rows and pages use compiled IEEE MA-L, MA-M, MA-S, and legacy IAB data for manufacturer lookup.

## Platform overview

Hotspotter currently targets one hardware profile: **LILYGO T-Deck Plus / ESP32-S3**, with a 320x240 display, GT911 touch, physical keyboard, five-way trackball with center-hold input lock, GPS, Wi-Fi, SD storage, battery telemetry, USB Serial/JTAG, and external PSRAM.

Board-specific physical facts stay behind the BSP. Product code consumes semantic services for Wi-Fi, GPS/time, display/input, storage, profiles, connectivity (including the NTP and gateway probes), characterization, capture, journals, Home, upload, updates, serial control and memory instead of configuring hardware directly. The UI is LVGL 9, rendered into the display service's framebuffer.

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
