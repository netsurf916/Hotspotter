# Hotspotter

Hotspotter is a travel-oriented Wi-Fi characterization tool for the **LILYGO T-Deck Plus / ESP32-S3**. It passively observes nearby Wi-Fi access points, selectively characterizes networks the device can legitimately join, preserves useful successful results, and presents current and historical connectivity information on the T-Deck.

Hotspotter is intentionally narrow in scope. It does not scan LAN hosts, enumerate subnets, or probe unrelated local services.

## Documentation map

This README is the main anchor for **what Hotspotter contains today**. Detailed current behavior is split only where a focused page is useful; future design and priorities belong in the roadmap.

| Area | Document | Purpose |
| --- | --- | --- |
| Product | **README.md** | Current supported hardware, primary surfaces, major behavior, and navigation |
| Development | [Getting started](docs/GETTING_STARTED.md) | Development environment, build/flash workflow, and contributor ramp-up |
| Development policy | [Coding style](docs/CODING_STYLE.md) | Required source, formatting, module-boundary, memory, persistence, and documentation conventions |
| Platform | [Architecture](docs/ARCHITECTURE.md) | Implemented service boundaries, memory, storage, input/display, connectivity, and OTA invariants |
| Domain | [Characterization policy](docs/CHARACTERIZATION.md) | Implemented eligibility, observation-session, status, retry, recharacterization, and persistence semantics |
| Applications | [Live](docs/apps/WIFI.md), [Hotspots](docs/apps/HOTSPOTS.md), [Updates](docs/apps/UPDATES.md), [System](docs/apps/SYSTEM.md) | Implemented user-facing behavior, controls, data interpretation, and current limitations |
| Planning | [Roadmap](docs/ROADMAP.md) | **Authoritative future planning**, unfinished work, and open design questions |
| Operations | [Firmware releases](docs/operations/RELEASING.md) | Candidate, release, browser-flasher, OTA-catalog, and publication runbook |
| Contribution | [Contributing](CONTRIBUTING.md) | Change checklist and architectural expectations |

The boundary is intentional: **README/app/domain/architecture pages describe current implementation; ROADMAP describes intended work.** Git history and pull requests remain the implementation history.

## Primary surfaces

Hotspotter has four bottom-tab surfaces:

1. **Live** — nearby named networks grouped by SSID/security, current/recent signal presentation, grouped detail with per-BSSID status/activity, credential entry, and explicit recheck.
2. **Hotspots** — read-only durable green/yellow characterization history from SD, grouped by SSID/security and sorted by the nearest known BSSID, with per-BSSID evidence drill-down.
3. **Updates** — stable release checks plus explicit compatible main/PR/draft/prerelease/release build browsing and A/B OTA installation.
4. **System** — battery/GPS/SD status, global input-lock state, display/list-retention settings, and touch-screen recalibration.

See the linked app pages in the [documentation map](#documentation-map) for exact current behavior and limitations.

## Characterization model

Active characterization is permitted only for:

- open networks; or
- secured networks with a matching user-supplied profile.

The current characterization sequence performs association/authentication, DHCP, and one certificate-validated HTTPS viability request. HTTP 200 produces **green**. A successful join/DHCP followed by a failed verified HTTPS viability request produces **yellow**. APs without a usable successful result remain **red/uncharacterized**.

Automatic characterization is signal-driven. Eligible observed BSSIDs enter automatic characterization at **-80 dBm or stronger**; after a failed automatic attempt, the same BSSID is retried in the current observation session only after RSSI improves by at least **4 dB** from the previous failed-attempt level. Successful green/yellow characterization ends automatic retries for that session.

Passive scans target **200 ms per channel**. A 14-channel sweep defines a **2.8-second nominal scheduling window**: after each scan, Hotspotter spends up to that nominal window starting strongest eligible characterization work. The window limits only when new automatic attempts may start; an attempt already running when it expires is allowed to finish or reach its own workflow timeouts (15 seconds for association/DHCP, 10 seconds for the HTTPS check), then scanning resumes. Two consecutive missed completed scans are tolerated; the third ends the observation session. **RECHECK** remains an explicit user-triggered path and bypasses the automatic RSSI gates while preserving ordinary eligibility.

A failed later attempt does not erase an already validated green/yellow result. Failed-attempt summaries are not currently retained as a separate model.

See [Characterization policy](docs/CHARACTERIZATION.md) for the domain contract.

## Persistence and identity

Durable successful characterization history is stored on removable SD as append-only JSON Lines and replayed into a PSRAM-backed runtime index. The current journal records BSSID/SSID/security identity, validated status/time, successful-characterization count, latest successful RSSI, network-configuration epochs, Cloudflare-reported public egress metadata when available, and aggregate location samples from successful characterizations.

Credentials and user-added network profiles are stored separately in internal LittleFS. Secrets are not written into normal SD characterization history or logs.

Hidden SSIDs are retained internally but are not actionable in the Wi-Fi list unless an authoritative AP-originated probe response exposes the SSID for the matching BSSID. Client probe requests alone are not treated as authoritative identity evidence.

BSSID detail uses compiled IEEE MA-L, MA-M, MA-S, and legacy IAB data for manufacturer lookup.

## Platform overview

Hotspotter currently targets one hardware profile: **LILYGO T-Deck Plus / ESP32-S3**, with a 320x240 display, GT911 touch, physical keyboard, trackball up/down scrolling with center-hold input lock, GPS, Wi-Fi, SD storage, battery telemetry, and external PSRAM.

Board-specific physical facts stay behind the BSP. Product code consumes semantic services for Wi-Fi, GPS/time, display/input, storage, profiles, connectivity, characterization, updates, and memory instead of configuring hardware directly.

Large/growable retained working sets use owner-managed PSRAM where practical. Internal RAM remains reserved for stacks, RTOS/driver state, DMA/peripheral-constrained buffers, and small fixed/latency-sensitive state.

## Build and flashing

Hotspotter targets ESP32-S3 with **ESP-IDF 6.1** and enforces **clang-format 18**.

~~~sh
idf.py set-target esp32s3
idf.py build
idf.py flash monitor
~~~

For complete setup, generated IEEE-data workflow, formatting commands, and development guidance, see [Getting started](docs/GETTING_STARTED.md). Contributors should also read [Coding style](docs/CODING_STYLE.md).

## Releases and OTA

Ready-for-review pull requests and `main` can produce short-lived candidate bundles. Durable releases use SemVer `vX.Y.Z` tags and are prepared deliberately. GitHub Pages hosts both the browser flasher and the bounded on-device OTA catalog.

The OTA installer streams an application image into the inactive A/B slot, verifies expected size and SHA-256, validates embedded application identity, re-reads flash and verifies the stored bytes, then selects the new slot for boot. ESP-IDF rollback remains active until mandatory startup initialization succeeds and Hotspotter confirms the image.

See [Firmware releases](docs/operations/RELEASING.md) for the operational workflow.

## License

MIT
