# Hotspotter architecture

This document defines the accepted architectural baseline for the implemented Hotspotter firmware. It describes current ownership and behavior; unfinished work and unresolved choices belong in the roadmap.

The [README](../README.md) is the product anchor. Detailed characterization behavior belongs in [CHARACTERIZATION.md](CHARACTERIZATION.md). Future work and unresolved implementation choices belong in [ROADMAP.md](ROADMAP.md).

## Central design paradigm

The **characterization service** is the product-domain center of Hotspotter. The engine is an internal implementation detail of that service, not an application-global object.

Everything else either:

1. supplies observations/evidence;
2. supplies user policy or identity material;
3. executes actions requested by characterization policy;
4. persists/restores engine knowledge; or
5. presents a curated view of engine state.

The characterization service must not become a god object. Wi-Fi drivers, credential storage, GPS, history persistence, UI rendering, and transport/probe implementations remain independent services/adapters with explicit contracts. Presentation code depends on the characterization service's semantic view contract, not on raw `wifi_service` scan records.

~~~text
Wi-Fi scan ─┐
GPS ────────┼──> observations ──> characterization service ──> semantic view state
probe results┘                         │
                                      ├──> characterization commands
profiles/credentials/policy ──────────┘
                                      │
history store <───────────────────────┘
~~~

## Observations and commands

Hotspotter distinguishes facts that happened from work the product requests.

Representative **observations** include AP seen/departed, RSSI/security metadata, GPS fixes, association/DHCP/HTTPS viability results, and completed characterization attempts.

Representative **commands** include scan, characterize, associate with an available profile, run a minimal probe set, persist history, and update/forget a profile.

Commands do not imply that the engine itself owns their implementation.

## AP, network, and profile abstractions

### Access point

An **AP** is the BSSID-specific radio entity observed over the air. It owns or references:

- BSSID;
- current RSSI/channel/security observations;
- observation-session state;
- current/last-observation location metadata;
- last-seen metadata; and
- AP-specific characterization/history.

BSSID is a strong practical identifier but not a cryptographic identity; it can be duplicated or spoofed.

### Logical network

A **network** groups facts meaningful above one radio, such as SSID, security mode, relationships among BSSIDs, historical usability, and association with a user profile.

SSID/security grouping is a presentation projection. The characterization service continues to expose BSSID-specific state so characterization, connectivity selection, observation sessions, geographic aggregates, and persistent history remain AP-specific. The Live UI groups named APs with the same SSID and advertised security mode, preferring a BSSID observed in the latest completed scan, then stronger characterization status, then stronger RSSI as the current representative. Within one SSID/security group, BSSIDs are assumed to be one network unless characterization evidence conflicts. `characterization_grouping` splits a group only when two BSSIDs that both have the evidence disagree on gateway/netmask, or on gateway MAC address (read passively from the station's ARP cache after a successful check). Missing evidence is never a reason to split: a BSSID without evidence joins the network whose evidence-bearing members are geographically nearest (flat-earth distance to their location centroid), or, without usable location, the network with the most evidence-bearing members. A BSSID with gateway/netmask but no gateway MAC (for example, older history) is placed the same way among networks sharing its gateway/netmask. Public egress IP is not used as evidence because carrier/NAT egress is shared across unrelated networks. Partitioning costs O(n·k) for n BSSIDs and k networks per group. When a group splits, networks are numbered by size and labelled with a `#N` suffix. Hidden SSIDs are retained internally but omitted from the actionable list unless an authoritative AP-originated probe response exposes the SSID for the matching BSSID. Once exposed, that SSID is retained for the BSSID across later scans that report only the hidden beacon, until a different SSID or security mode is observed for it. Client probe requests alone are not treated as authoritative identity evidence. The Live list is scrollable, and presentation selection tracks the logical network as well as the current representative BSSID so representative changes do not strand the detail UI. If the selected network disappears entirely, detail/credential views are dismissed back to the list rather than retaining a dead record.

### Network profile

A **profile** represents configured/user-supplied knowledge, not observed evidence. The current profile record contains a stable ID, SSID, security mode, password, and whether the network was explicitly added by the user.

Credentials stay behind a credential/profile service. Characterization references profiles rather than owning secrets.

## Characterization state versus attempts

A failed recharacterization does not automatically erase prior green/yellow knowledge. The current model preserves the validated result while the failed request ends, but it does not retain a separate latest-attempt record or count. Exact current attempt/session policy belongs in [Characterization policy](CHARACTERIZATION.md).

## Eligibility

An AP is eligible for active characterization when:

- the network is open; or
- an applicable profile supplies credentials.

Unknown secured networks are observed passively but are not actively joined.

Credential entry creates/updates a profile and can immediately make an observed AP eligible. Saving an empty password for an existing profile removes that profile; matching secured APs become ineligible, their queued or pending manual work is withdrawn, and an attempt already in flight ends without a result.

## Observation-session model

Characterization freshness is primarily tied to **observation continuity**, not elapsed time.

Each BSSID has an observation session:

1. first visibility starts the session;
2. scan/GPS observations update current state;
3. the baseline tolerates two consecutive missed completed scans;
4. the third consecutive miss ends the session;
5. queue membership still requires visibility in the latest completed scan; and
6. reappearance after session end starts a new session.

For green/yellow APs, remaining continuously observable does not cause periodic active retesting.

Reappearance after an ended session permits a new characterization attempt because the device has left and returned to the AP's observable environment.

The current baseline starts automatic characterization at -80 dBm or stronger. A failed automatic attempt can retry within the same observation session only after RSSI improves by at least 4 dB from the previous failed-attempt level; a successful green/yellow result stops further automatic retries for that session. Reappearance after session end permits a fresh first attempt even when historical green/yellow state is retained.

## Probe architecture

Characterization should be layered and traffic-conscious.

The implemented baseline currently provides:

- **association** — authentication/association plus DHCP through the Wi-Fi/connectivity services;
- **basic viability** — one certificate-validated HTTPS request to Cloudflare's globally distributed `/cdn-cgi/trace` endpoint, which also provides public egress-IP and serving-colo metadata.

The characterization service chooses when the implemented join/HTTPS sequence is needed. Probe work is single-flight and does not create unrelated background chatter.

Hotspotter must not enumerate hosts, scan subnets, probe unrelated LAN services, or otherwise behave like a reconnaissance tool.

## Status derivation

Green/yellow/red is derived domain state, not UI state.

The current executable baseline derives:

- **Green**: association/DHCP succeeded and the certificate-validated Cloudflare trace request returned HTTP 200.
- **Yellow**: association/DHCP succeeded but the verified HTTPS viability probe did not pass.
- **Red**: no usable characterization has yet been established for the AP.

Security type and profile/user-added state remain separate from characterization color. The current baseline does not classify captive portals or retain a separate recent-attempt error model.

## Persistence model

Persistent characterization history is stored on removable SD as an append-only JSON Lines journal and replayed into a growable PSRAM-backed runtime index. The persistence adapter remains beneath the characterization domain so filesystem and journal details do not leak into presentation or policy code.

The journal is not a passive RF archive. A BSSID becomes durable after a meaningful green or yellow characterization. Passive-only/red observations remain transient. The current journal preserves BSSID/SSID/security identity, validated status/time, successful-characterization count, latest successful RSSI, network-configuration epochs, the gateway MAC address observed during the latest successful check (grouping evidence only), the latest Cloudflare-reported public egress IP/serving colo when available, and successful-characterization geographic aggregation. Public egress metadata and the gateway MAC are informational and are intentionally excluded from network-epoch material-change decisions. Failed-attempt summaries and broader passive-observation statistics remain roadmap work.

### Geographic aggregation

The current durable geographic aggregate is updated from valid GPS samples attached to successful green/yellow characterizations. When a durable BSSID has no location sample (for example, it was characterized before GPS had a fix), the characterization service backfills exactly one sample from the first later observation of that BSSID with a valid fix; the history adapter records it as a distinct `location` journal record and replays it into the same aggregate. Backfill writes are deferred from the observation path and rate-limited. The aggregate exposes a centroid for history presentation without storing every raw point.

### Write behavior

The live working set and deferred dirty history use managed PSRAM. Meaningful history updates are appended to the SD journal; unavailable/failed writes remain queued and are retried when the journal becomes available. Journal compaction/retention policy and fuller SD loss/reinsert recovery remain roadmap work.

## Platform/foundation boundary

Platform modules should remain product-general. Hotspotter reuses CaMo-derived platform/runtime abstractions where they provide a durable capability boundary, while product-specific behavior remains above those services. Do not copy unrelated CaMo application features merely to satisfy implementation convenience, and do not collapse a useful platform abstraction into Hotspotter-specific code just to reduce file count.

### Abstraction discipline

A new abstraction is justified only when it owns a distinct concern, lifecycle, policy, resource, or reusable contract that is not already provided by an existing layer. A wrapper that merely renames, scopes, serializes, or forwards an existing API is not sufficient justification by itself.

Before introducing a new service/layer:

1. identify the missing concept and who owns it;
2. verify that an existing platform/service contract cannot already express it cleanly;
3. state what behavior or policy the new boundary owns;
4. prefer direct composition when the proposed layer would only delegate; and
5. keep data serialization with the service that owns the schema unless multiple independent consumers establish a genuine shared serialization contract.

Abstractions should be introduced from demonstrated need rather than anticipated reuse.

Hotspotter uses the same layering discipline where it fits.

Proposed responsibilities:

- **bsp/** — fixed T-Deck Plus wiring, board controllers, physical facts;
- **services/** — semantic capabilities such as Wi-Fi scan/station connection, GPS, storage, display, touch/gestures, keyboard/trackball, connectivity arbitration, probing, profiles, updates, and time;
- **core/** — product-agnostic events, logging, scheduling, and common data structures; normalized input and completed gesture events are published here in addition to their queue APIs;
- **app/** / **ui/** — reusable lifecycle/input/presentation support if useful;
- **product/domain** — characterization engine, observation/session policy, network/profile model, persistence adapters, and Hotspotter UI.

Domain/application code does not configure GPIO, SPI, I2C, UART, display/touch controllers, or Wi-Fi internals directly. Services expose semantic operations rather than ESP-IDF peripheral handles.

## T-Deck Plus platform direction

Hotspotter targets one board profile: **LILYGO T-Deck Plus / ESP32-S3**.

RFScout-style runtime board fingerprinting is not implemented or required for the single supported board. Fixed physical facts remain isolated behind the BSP.

The display and SD card share one SPI host. The BSP owns a recursive whole-operation bus lock for that shared resource: the display service holds it for a complete frame update until its DMA completes, and the storage service holds it (through its storage I/O arbitration) for every SD filesystem/raw operation. This prevents an SD command from starting while display DMA still owns the bus. A display update that cannot obtain the bus within 250 ms skips that frame.

Implemented reusable capabilities include the 320x240 display, GT911 touch with runtime recalibration, keyboard, trackball up/down navigation with center-hold global input lock, GPS/NMEA with GPS-fed UTC, Wi-Fi scanning/station association, SD storage, internal configuration storage, battery telemetry, and external PSRAM.

## Memory policy

The characterization working set, history runtime index, UI history/group arrays, log buffer, Wi-Fi scan storage, and OTA acquisition catalog buffer use external PSRAM, primarily through the owner-managed memory service. The characterization working set grows dynamically rather than imposing a fixed retained-AP ceiling; PSRAM exhaustion may force recycling of an inactive departed entry.

Internal RAM remains preferred for task stacks, driver/RTOS state, latency-sensitive state, DMA/peripheral-constrained buffers, and genuinely small fixed metadata. The current update service still retains a fixed 32 KiB catalog working copy plus its materialized build table as static service state, and cJSON uses its configured/default allocator rather than the owner-managed memory service; this is documented as a current limitation in [Updates](apps/UPDATES.md) and tracked for cleanup in [Roadmap](ROADMAP.md).

Avoid large automatic stack objects. The main task, which runs UI rendering, characterization orchestration, and OTA catalog parsing, is configured with an 8 KiB stack. Public APIs make ownership/lifetime explicit.

## UI boundary

The UI is a projection of characterization-service state. The data path and action path are intentionally service-oriented:

- list/detail screens obtain AP rows from the characterization service;
- the UI does not consume raw `wifi_service` records;
- status color, eligibility, security label, profile/user-added state, current-observation state, and pending state are service-owned semantics;
- tapping **Recharacterize** calls the characterization service request API;
- the service decides whether credentials/policy allow the request and owns all association/probe work.

Presentation retention is intentionally separate from observation truth: the characterization service marks whether a BSSID is currently observed and retains last-observation time/location metadata, while the UI may keep a recently absent row visible according to persisted time/distance thresholds. A retained row is not currently observable for queueing, connectivity selection, RSSI truth, or location evidence.

Exact user-facing behavior belongs in [Live](apps/WIFI.md), [Hotspots](apps/HOTSPOTS.md), [Updates](apps/UPDATES.md), and [System](apps/SYSTEM.md).

It must not independently decide status colors, characterize networks, or manipulate credentials or journal storage directly.

Touch is primary. Keyboard support is used by the credential editor; trackball up/down scrolling and the center-hold lock gesture are available through normalized input. The input service owns a session-only global input lock toggled by a two-second trackball-center hold. While locked, keyboard and trackball actions are suppressed before reaching application code; the gesture service likewise suppresses completed touch gestures while raw physical activity remains visible to display-idle so any input can still wake the display. A wake press is consumed before normal interaction, and the lock/unlock hold itself does not leak through as a second action. The credential editor persists profiles through `profile_service` onto the LittleFS-backed persistent store and immediately hands the AP back to the characterization service; an empty password removes the profile instead and only notifies the characterization service of the profile change. Normalized keyboard/trackball input and completed gestures are also published on the common event bus.

### Visual identity

Firmware UI primitives use a shared Hotspotter theme derived from the project logo rather than screen-local colors. Dark charcoal/green surfaces form the base. Saturated green, yellow, and red are used sparingly for text, compact status indicators, and small accents rather than large filled backgrounds; controls and navigation retain subdued dark surfaces for visual comfort. The web flasher follows the same palette and visual hierarchy.

Burn-in mitigation belongs to the reusable display layer. The logical framebuffer remains a stable 320x240 coordinate space while presentation moves through a deterministic one-pixel nine-position pattern every 30 seconds. The display service schedules the re-presentation even for otherwise static screens; newly exposed edge pixels are black.

Screen-off is fail-dark. The backlight is disabled before panel display-off/sleep is attempted, and a panel low-power failure must not restore brightness to a retained static image. The retained logical framebuffer is presented again only when the display is explicitly woken.

The SYSTEM settings screen exposes the display policy owned by `display_idle`: active brightness, dim timeout, and screen-off timeout. Those values remain persisted by `display_idle` through `persistent_store`; the UI only edits the owning service's policy. The same settings screen exposes UI-owned Wi-Fi list retention thresholds for elapsed time and distance since the last real observation.

## Security and privacy

- Never log credentials, tokens, or secret profile material.
- Secrets do not belong in AP/history tables.
- Persistent history is location-sensitive data; the latest public egress IP can also be account/location-correlatable metadata, and the stored gateway MAC is a hardware identifier of the visited network's router.
- Prefer aggregate geographic history to indefinite raw GPS traces.
- Probes target configured, known-purpose endpoints and generate minimum necessary traffic.

## Documentation ownership

- README.md: current product anchor and documentation map.
- docs/ARCHITECTURE.md: implemented shared boundaries/invariants.
- docs/CHARACTERIZATION.md: implemented characterization behavior/policy.
- docs/apps/*.md: implemented user-facing tab behavior and current limitations.
- docs/ROADMAP.md: authoritative future implementation, priorities, and open questions.
- docs/GETTING_STARTED.md: contributor ramp-up.
- docs/CODING_STYLE.md: source/interface/documentation conventions.
- docs/operations/RELEASING.md: release operations.
- CONTRIBUTING.md: contributor checklist.


## Firmware release and OTA architecture

Hotspotter uses one artifact pipeline for browser flashing and in-device OTA.

Release/candidate packaging validates the project name, ESP32-S3 target, 16 MB flash settings, and the expected A/B partition offsets before publishing anything. The package contains a combined clean-install image, an application-only OTA image, SHA-256 metadata, ESP Web Tools manifest, and deterministic archive/checksum material.

GitHub Pages publishes the static browser flasher plus a bounded OTA catalog derived from the same candidate/release inventory. OTA compatibility is defined by the tuple:

- project: hotspotter;
- hardware target: t-deck-plus;
- IDF target: esp32s3; and
- partition layout: ab-v1.

The embedded updater separates catalog selection, HTTPS acquisition, and image installation. The normal check path considers only newer published non-prerelease releases using semantic-version ordering. The explicit build browser exposes every compatible entry retained in the Pages OTA catalog, including current main, open PR candidates, prepared drafts, prereleases, and published releases; exact-build installation does not pretend candidate identifiers participate in SemVer ordering. The installer streams into the inactive OTA partition, verifies the downloaded SHA-256, validates ESP-IDF application metadata/project identity, re-reads flash and verifies the stored image hash, and marks the verified slot as the next boot target. The update service then exposes a brief validated-success UI state before transitioning through a short rebooting state and restarting; reboot is intentionally deferred long enough for the normal UI render loop to make successful verification visible to the user. Leaving the Updates tab before commit cancels acquisition/install and leaves the current slot bootable.

ESP-IDF rollback is enabled. A newly booted OTA image remains pending until mandatory startup initialization and UI initialization succeed and Hotspotter calls the OTA confirmation hook. A reset/crash before confirmation causes ESP-IDF rollback. The current project baseline does not enable Secure Boot, signed-app enforcement, or flash encryption; OTA authenticity therefore ultimately relies on the HTTPS/publication channel rather than a device-anchored firmware signing key.


## Connectivity arbitration

Hotspotter does not use a multi-application foreground/session framework, so shared radio ownership is handled by a product-general **connectivity service**.

Service consumers request a connectivity capability rather than directly taking ownership of Wi-Fi. The connectivity service arbitrates competing requests and selects the best currently visible characterized network.

The current arbitration rules are:

1. a consumer that is currently **visible/foreground** receives a strong priority boost over background consumers;
2. within a connectivity request, networks explicitly added by the user are preferred over opportunistic/open networks;
3. among otherwise equivalent candidates, a stronger characterization result wins;
4. RSSI is the final tie-breaker.

For internet-requiring operations such as OTA, only a validated green characterization is considered suitable. Yellow means unrestricted outbound connectivity has not been established and is not used for firmware updates. While Update is actively connecting or connected, characterization does not start new passive scans or new characterization work; when Update has no suitable candidate, passive scanning continues so discovery can still make progress.

Visibility is a semantic signal supplied by presentation/navigation state, not a direct permission to manipulate hardware. The connectivity service remains the sole owner of station-selection policy and Wi-Fi ownership arbitration.

This replaces the useful part of CaMo's app-foreground orchestration without requiring Hotspotter to adopt a multi-app framework.


## Storage model

Hotspotter intentionally separates internal device configuration from removable historical data.

### Internal LittleFS

The internal `storage` partition is mounted as LittleFS and exposed through a general atomic `persistent_store` record abstraction. On initial mount registration returning `ESP_FAIL`, the current recovery policy formats the internal LittleFS partition and retries the mount; that recovery can erase profiles, touch calibration, display policy, and Live-list retention settings. Higher layers build on the store abstraction:

```text
LittleFS
  -> persistent_store      atomic logical-key byte records
     -> profile_service    owns profile schema and JSON serialization
```

Credentials and user-added network profiles live here as JSON profile data owned and serialized directly by `profile_service`. Profiles are optional user data: an unreadable or incompatible profile record does not stop boot. `profile_service` preserves the raw record under a separate quarantine key, logs the failure without logging its contents, and starts with no profiles. Each profile has a stable profile ID, SSID, security mode, password, and user-added flag. Matching is currently performed against observed SSID/security; the SD characterization journal does not store a profile reference. Passwords/PSKs do not belong in the SD characterization history.

### SD card

The removable SD card is the home for larger/historical product data. Completed green/yellow characterizations that cannot be appended immediately are retained as ordered PSRAM-backed pending history records containing the original validation timestamp, network configuration, RSSI, status, and GPS snapshot; the characterization service flushes them once the history journal becomes available.

Current SD-resident data includes:

- human-readable JSONL characterization/network/AP history;
- geographic aggregates/history;
- logs and diagnostics; and
- other retained datasets that should not consume internal flash.


This separation means removal or corruption of the SD card does not erase user credentials/configuration, while replacing or exporting the SD card does not expose the internal credential document through the normal history journal.

## RFScout platform parity

Hotspotter uses RFScout as the reference for mature reusable platform capabilities, but parity is defined by **responsibility and behavior**, not by copying file structure. A capability may live in a different service when that produces a cleaner ownership boundary for Hotspotter.

| RFScout platform concept | Hotspotter equivalent | Disposition |
| --- | --- | --- |
| Runtime board/platform abstraction | Fixed T-Deck Plus BSP | Equivalent responsibility; runtime board discovery is unnecessary while Hotspotter supports one board. |
| Semantic event bus | core/event | Equivalent and extended with monotonic timestamps and normalized input/gesture payloads. |
| Input provider normalization | keyboard/touch/gesture/trackball services | Equivalent for T-Deck hardware; global input lock suppresses UI actions while preserving wake activity. |
| Display framebuffer/low-power control | display | Equivalent responsibility. |
| Global display idle/brightness policy | display_idle | Equivalent responsibility; the service owns and persists its brightness/dim/off policy directly through persistent_store. |
| Battery telemetry | battery | Equivalent for available T-Deck hardware: voltage and estimated SOC. Charger/current/external-power fields are not fabricated. |
| Protective power actions | display-off via display_idle | Only fail-dark display-off is implemented; no automatic device power-off/low-battery shutdown policy is present. |
| Authoritative device time | time_service | GPS/manual sources, UTC formatting, timezone support, and a reusable SNTP client capability. GPS currently feeds the service directly; product flow does not yet invoke SNTP comparison/fallback. |
| Internal durable record storage | persistent_store on LittleFS | Equivalent responsibility. Services own their own schemas/serialization rather than generic config/JSON wrapper layers. |
| SD mount/health/capacity | storage | Equivalent responsibility, including serialized raw/filesystem I/O. Initial card absence may recover on later insertion; loss of previously mounted media is latched to protect open files. |
| Asynchronous bounded SD logging | log_writer | RFScout behavior adapted to Hotspotter: buffered JSON-lines, bounded rotating segments, free-space reserve, GPS/time enrichment, and storage arbitration. |
| Owner-aware PSRAM | memory | RFScout app ownership generalized to service/domain owner IDs with allocation statistics and bulk reclamation. |
| Temporary infrastructure Wi-Fi | wifi_service + connectivity_service | Equivalent mechanism plus Hotspotter-specific arbitration and BSSID/profile semantics. |
| Passive BLE observation | none | Intentionally excluded; Hotspotter currently needs Wi-Fi observation only. |
| GPS observation | gps | Equivalent T-Deck GPS capability and GPS UTC feed into the shared time service. |
| OTA acquisition/install/rollback | services/update + OTA catalog | RFScout-derived framework retained from project start. |
| System-event history/notification presentation | event bus + SD event logging | Semantic events and SD event logging are implemented; no app-aware history/overlay presentation is present. |
| Persistent device configuration monolith | service-owned settings on persistent_store | Intentionally different. Hotspotter avoids recreating a broad config service when the owning service can persist its own small schema directly. |
| GPS breadcrumb recorder | none | Intentionally excluded: Hotspotter aggregates AP geographic history instead of retaining an independent raw location trail. |
| App framework/session/manager/provider orchestration | none | Explicitly excluded for the current single-application product. Connectivity visibility/arbitration replaces only the foreground-resource semantic Hotspotter actually needs. |
| RFScout-specific radio, thermal, surveillance, notification, and feedback services | none | Product/hardware specific and not part of the Hotspotter baseline. |

When RFScout gains a new reusable platform capability, Hotspotter should evaluate the **missing responsibility** rather than mechanically porting the implementation. If Hotspotter already has an equivalent owner, extend that owner instead of adding a parallel abstraction.
