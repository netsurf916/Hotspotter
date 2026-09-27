# Hotspotter

Hotspotter is a travel-oriented Wi-Fi characterization tool for the **LILYGO T-Deck Plus / ESP32-S3**.

Its purpose is not broad network reconnaissance. Hotspotter passively observes nearby Wi-Fi access points, selectively characterizes networks the device can legitimately join, remembers useful results, and presents the most interesting connectivity options first.

The central product abstraction is the **characterization service**. It owns the characterization engine and exposes semantic AP/network state to the rest of the firmware. Wi-Fi scanning, GPS, credentials, connectivity probes, and persistence feed that service; the UI consumes its curated state and issues service-level requests rather than touching wireless mechanisms directly.

## Product principles

- **Benign by default.** Passive observation is cheap and continuous; active network interaction is deliberately constrained.
- **Only characterize eligible networks.** Hotspotter may actively test an open network or a secured network for which the user has supplied credentials.
- **Characterization is persistent evidence.** A later failed connection attempt does not immediately erase a previously successful characterization.
- **Observation continuity matters more than wall-clock age.** A continuously visible AP does not need periodic active traffic merely because time has passed.
- **Leaving and returning is meaningful.** When an AP has been absent long enough to end an observation session and later reappears, it becomes eligible for a fresh characterization attempt.
- **Useful results lead the UI.** Green and yellow networks are the primary display content; green receives priority when screen space is constrained.
- **Network properties and usability are separate.** OPEN/WEP/WPA/WPA2/WPA3/KNOWN/PORTAL are textual badges or metadata. Green/yellow/red describes observed usability.
- **Historical knowledge is persistent.** Green/yellow BSSID history is stored on SD in the append-only JSONL journal and can be rehydrated when an AP is rediscovered.
- **Credentials are policy input, not characterization state.**
- **AP identity and logical network identity are distinct.** BSSID-specific radio/location history rolls up beneath logical network/profile information such as SSID, security, credentials, and policy.

## Status model

| Status | Meaning |
| --- | --- |
| **Green** | The device successfully joined the network and required outbound connectivity checks passed. |
| **Yellow** | The device joined or otherwise reached a meaningful intermediate state, but unrestricted outbound connectivity was not confirmed; examples include captive portal or restricted connectivity. |
| **Red** | Hotspotter does not yet have a usable characterization for the AP, including connection/authentication/DHCP failure or an eligible network that has not yet succeeded. |

Red is intentionally not equivalent to secured. A known WPA/WPA2/WPA3 AP uses the same green/yellow/red usability model as an open network.

A failed recharacterization of a historically green/yellow AP is recorded as attempt evidence rather than immediately replacing the prior successful characterization.

## Characterization policy

Hotspotter may automatically:

- perform passive Wi-Fi scans;
- update RSSI and observation metadata;
- associate GPS observations with visible APs;
- rehydrate matching stored green/yellow history for rediscovered APs;
- characterize a newly observed eligible AP; and
- characterize a previously successful AP again after its prior observation session ends and the AP later reappears.

The current baseline allows one automatic attempt per eligible BSSID per observation session. Conservative same-session retry/backoff remains planned.

A green/yellow AP that remains continuously observable is **not periodically recharacterized merely because time passes**. The user can explicitly request recharacterization from the AP detail view with **RECHECK**.

A BSSID begins an observation session when visible. The baseline tolerates two consecutive missed completed scans and ends the session on the third miss. Queue membership still requires current visibility, so a missed scan immediately removes pending automatic work without prematurely ending the observation session. GPS-assisted departure refinement remains planned.

## Characterization workflow

The executable baseline currently performs:

1. association/authentication;
2. DHCP completion; and
3. one certificate-validated HTTPS request to the configured Hotspotter endpoint.

HTTP 200 produces green. Association/DHCP success followed by a failed verified HTTPS viability probe produces yellow. More detailed DHCP configuration evidence, decomposed DNS/TCP evidence, captive-portal classification, configured TLS identity expectations, and GPS/NTP comparison remain planned extensions.

Routine testing uses the minimum traffic necessary to establish usability. Hotspotter does not scan hosts, enumerate local subnets, or probe unrelated LAN services.

## Persistent history

Persistent characterization history is stored on removable SD as a human-readable append-only JSON Lines journal (`/sdcard/history/hotspotter.jsonl`) and replayed into a PSRAM-backed runtime index at startup.

Transient scan state remains in RAM/PSRAM. Durable persistence is intentionally selective: a BSSID enters durable history after it produces meaningful green or yellow characterization. Passive-only/red noise is not retained indefinitely. The current journal preserves validated status, validation time, successful-characterization count, latest successful RSSI, configuration epochs, and successful-characterization geographic samples. Failed-attempt summaries and broader passive-observation aggregation remain roadmap work.

Persistent data is reserved for useful historical knowledge such as:

- AP identity (BSSID) and logical network relationship;
- SSID/security metadata;
- first/last seen and observation counts;
- last validated characterization;
- latest/recent attempt summary;
- RSSI aggregates;
- GPS observation bounds and centroid;
- successful/failed characterization counts;
- known-network/profile relationship; and
- freshness/session metadata.

GPS history is summarized rather than logged indefinitely. The current journal aggregates valid location samples captured with successful green/yellow characterizations; broader passive-observation updates can extend those aggregates later without retaining every raw point.

## User experience

The primary screen is status-first by default, with RSSI as the tie-breaker within a status. Green and yellow results therefore rise above red/uncharacterized candidates, which remain reachable by scrolling. Additional sorting modes remain planned.

~~~text
● Hotel_Guest      -58 dBm   [OPEN] [PORTAL]
● PhoneHotspot     -61 dBm   [WPA2] [KNOWN]
● Cafe_Free        -67 dBm   [OPEN]
~~~

The color indicator represents characterization status. Textual badges represent security/profile facts. Firmware UI and the browser flasher share the visual language established by the Hotspotter logo: dark charcoal/green surfaces, vivid green as the primary accent, yellow for caution/limited states, and red reserved for unavailable/error semantics.

Touch is a primary interaction. Selecting an AP opens its detail view; **RECHECK** explicitly requests recharacterization. Detail views can expose association/DHCP/DNS/TLS evidence, timestamps, recent failed attempts, historical bounds, and profile information.

## Documentation map

| Area | Document | Purpose |
| --- | --- | --- |
| Product | **README.md** | Product intent, accepted baseline behavior, and documentation map |
| Architecture | [Architecture](docs/ARCHITECTURE.md) | Layering, ownership, engine contracts, persistence, hardware/platform abstractions, and UI/service boundaries |
| Characterization | [Characterization policy](docs/CHARACTERIZATION.md) | Detailed eligibility, observation-session, retry, recharacterization, status, and probe semantics |
| Development | [Getting started](docs/GETTING_STARTED.md) | Toolchain and contributor ramp-up |
| Development policy | [Coding style](docs/CODING_STYLE.md) | Source, formatting, module-boundary, memory, and documentation conventions |
| Planning | [Roadmap](docs/ROADMAP.md) | Authoritative future implementation plan and unresolved design work |
| Operations | [Firmware releases](docs/operations/RELEASING.md) | Candidate bundles, browser flashing, GitHub Releases, Pages catalogs, and OTA publication |
| Contribution | [Contributing](CONTRIBUTING.md) | Change checklist and contributor expectations |

## Platform direction

Hotspotter targets the **LILYGO T-Deck Plus** and ESP32-S3. It intentionally borrows the clean platform separation used by the sibling CaMo project where appropriate:

- board-specific physical facts behind a T-Deck BSP;
- semantic services instead of application access to GPIO/buses/device handles;
- normalized keyboard/touch/gesture input;
- GPS as a reusable service;
- managed Wi-Fi mechanism separated from product connection policy;
- SD/removable storage separated from internal configuration storage;
- PSRAM for retained/growable application state; and
- explicit lifecycle/ownership for asynchronous work.

Hotspotter uses ESP-IDF 6.1 for CI/release builds.

## License

MIT

## Firmware delivery

Hotspotter uses the same release lifecycle pattern as RFScout: successful main/PR builds produce short-lived candidate bundles, GitHub Releases provide durable versioned bundles, GitHub Pages hosts the browser flasher, and the same Pages inventory generates the on-device OTA catalog. The Updates tab performs ordinary stable-release checks and also exposes explicit compatible build selection for current main, open PR candidates, prepared drafts, prereleases, and published releases. OTA streams the application-only image into the inactive A/B slot, verifies it before boot selection, then reboots; first-boot confirmation preserves ESP-IDF rollback behavior. Clean installs and recovery use the combined image from offset 0.

