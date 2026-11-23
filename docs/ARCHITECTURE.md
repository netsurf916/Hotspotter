# Hotspotter architecture

This document defines the accepted architectural baseline for the implemented Hotspotter firmware. It describes current ownership and behavior; unfinished work and unresolved choices belong in the roadmap.

The [README](../README.md) is the product anchor. Detailed characterization behavior belongs in [CHARACTERIZATION.md](CHARACTERIZATION.md). The serial command set is in [SERIAL_CONTROL.md](SERIAL_CONTROL.md). Future work and unresolved implementation choices belong in [ROADMAP.md](ROADMAP.md).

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

Around that center sit services that record and deliver field data without changing characterization truth: the packet capture, the sightings and breadcrumb journals, the Home presence service, and the RFScoutWeb upload client.

~~~text
Wi-Fi sniffer ──> capture_service ──> /sdcard/captures (PCAPNG) ─┐
eligible APs ──> sightings ─────────> /sdcard/sightings ─────────┤
GPS ───────────> breadcrumbs ───────> /sdcard/breadcrumbs ───────┼──> upload_service ──> RFScoutWeb
history journal ────────────────────> /sdcard/history ───────────┤        ▲
log_writer ─────────────────────────> /sdcard/logs ──────────────┘        │
                                                          home_service ───┘ (automatic runs)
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

SSID/security grouping is a presentation projection, built in `ui/ui_model.c`. The characterization service continues to expose BSSID-specific state so characterization, connectivity selection, observation sessions, geographic aggregates, and persistent history remain AP-specific. The Nearby view groups named APs with the same SSID and advertised security mode, preferring a BSSID observed in the latest completed scan, then stronger characterization status, then stronger RSSI as the current representative. Within one SSID/security group, BSSIDs are assumed to be one network unless characterization evidence conflicts. `characterization_grouping` splits a group only when two BSSIDs that both have the evidence disagree on gateway/netmask, or on gateway MAC address (read passively from the station's ARP cache after a successful check). Missing evidence is never a reason to split: a BSSID without evidence joins the network whose evidence-bearing members are geographically nearest (flat-earth distance to their location centroid), or, without usable location, the network with the most evidence-bearing members. A BSSID with gateway/netmask but no gateway MAC (for example, older history) is placed the same way among networks sharing its gateway/netmask. Public egress IP is not used as evidence because carrier/NAT egress is shared across unrelated networks. Partitioning costs O(n·k) for n BSSIDs and k networks per group. When a group splits, networks are numbered by size and labelled with a `#N` suffix.

Hidden SSIDs are retained internally but omitted from the actionable list unless an authoritative AP-originated probe response exposes the SSID for the matching BSSID. Once exposed, that SSID is retained for the BSSID across later scans that report only the hidden beacon, until a different SSID or security mode is observed for it. Client probe requests alone are not treated as authoritative identity evidence.

A network page tracks the logical network by SSID/security and its current representative BSSID, so representative changes do not strand it. If the network disappears entirely, the page stays open and shows **Out of range**.

### Network profile

A **profile** represents configured/user-supplied knowledge, not observed evidence. The current profile record contains a stable ID, SSID, security mode, password, and whether the network was explicitly added by the user.

Credentials stay behind a credential/profile service. Characterization references profiles rather than owning secrets.

### Home network

A **Home** is a user-marked network where the device sits for long periods. It is owned by `home_service`, not by characterization or profiles: it records the SSID and security mode, up to 12 BSSIDs, the gateway/netmask and gateway MAC seen there, and a location. A Home does not hold a password; joining it uses the matching profile. See [Home networks and automatic upload](#home-networks-and-automatic-upload).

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

Hotspotter must not enumerate hosts, scan subnets, probe unrelated LAN services, or otherwise behave like a reconnaissance tool. Packet capture is receive-only: it records frames the radio hears while scanning and sends nothing.

## Status derivation

Green/yellow/red is derived domain state, not UI state.

The current executable baseline derives:

- **Green**: association/DHCP succeeded and the certificate-validated Cloudflare trace request returned HTTP 200.
- **Yellow**: association/DHCP succeeded but the verified HTTPS viability probe did not pass.
- **Red**: no usable characterization has yet been established for the AP.

Security type and profile/user-added state remain separate from characterization color. The current baseline does not classify captive portals or retain a separate recent-attempt error model. The view structure has a `captive_portal` flag, but the service always leaves it false, so yellow is presented as **Limited**.

## Persistence model

Persistent characterization history is stored on the encrypted SD card as an append-only JSON Lines journal (`/sdcard/history/hotspotter.jsonl`) and replayed into a growable PSRAM-backed runtime index. The persistence adapter remains beneath the characterization domain so filesystem and journal details do not leak into presentation or policy code.

The journal is not a passive RF archive. A BSSID becomes durable after a meaningful green or yellow characterization. Passive-only/red observations remain transient in the characterization model. The current journal preserves BSSID/SSID/security identity, validated status/time, successful-characterization count, latest successful RSSI, network-configuration epochs, the gateway MAC address observed during the latest successful check (grouping evidence only), the latest Cloudflare-reported public egress IP/serving colo when available, and successful-characterization geographic aggregation. Public egress metadata and the gateway MAC are informational and are intentionally excluded from network-epoch material-change decisions. Failed-attempt summaries remain roadmap work.

Separate journals record raw passive data for upload: see [SD journals](#sd-journals) and [Packet capture](#packet-capture).

### Geographic aggregation

The current durable geographic aggregate is updated from valid GPS samples attached to successful green/yellow characterizations. When a durable BSSID has no location sample (for example, it was characterized before GPS had a fix), the characterization service backfills exactly one sample from the first later observation of that BSSID with a valid fix; the history adapter records it as a distinct `location` journal record and replays it into the same aggregate. Backfill writes are deferred from the observation path and rate-limited. The aggregate exposes a centroid for history presentation without storing every raw point.

### Write behavior

The live working set and deferred dirty history use managed PSRAM. Meaningful history updates are appended to the SD journal; unavailable/failed writes remain queued and are retried when the journal becomes available. Journal compaction/retention policy and fuller SD loss/reinsert recovery remain roadmap work.

## SD journals

Two journals record where things were, for RFScoutWeb. Both are written from the main loop about once a second, need a valid clock, and drop what they hold when no card is mounted.

- **Sightings** (`services/characterization/sightings.c`). The characterization service offers every observation of an eligible, named AP. The first observation of a BSSID is recorded with or without a fix; later ones only with a fix no older than 3 s that is at least 50 m from the BSSID's last recorded point. The movement gate tracks 256 BSSIDs, least recently used first out; at most 48 lines wait for the next flush. Lines are `{"schema":1,"type":"observation","source":"wifi","address":…,"utc":…,"rssi":…,"channel":…,"lat":…,"lon":…,"ssid":…,"auth_mode":…}` in 256 KiB segments `/sdcard/sightings/sightings-NNNNNNNN.jsonl`; the newest 32 segments are kept.
- **Breadcrumbs** (`services/location/breadcrumbs.c`). A GPS track: one line per sample with a fix no older than 3 s, `{"type":"breadcrumb","utc":…,"lat":…,"lon":…,"speed_mph":…,"alt_m":…,"sats":…}`, in one file per UTC day, `/sdcard/breadcrumbs/breadcrumbs-YYYY-MM-DD.jsonl`. The interval follows speed: 60 s when still, about 30 s at walking pace, 1 s at 10 m/s and above. While still (below 0.5 m/s), a sample is written only after 8 m of movement or 10 minutes. Breadcrumbs have no retention limit and no off switch; only their upload can be turned off.

## Packet capture

`services/capture/capture_service.c` records the 802.11 frames the radio hears into PCAPNG files on the SD card, in the block layout RFScout Wardriving writes, so RFScoutWeb imports both the same way.

- **Source.** The Wi-Fi service runs the promiscuous sniffer during passive scans and keeps it on between back-to-back scans; it turns it off before any station association. Its receive callback hands every management, data and control frame to `capture_service_frame()`. Capture therefore follows the scan across the channels the regulatory setting allows, at 200 ms per channel, and gets nothing while the station is joined.
- **Hand-off.** The callback runs on the Wi-Fi driver task and never blocks. It takes one of 96 preallocated PSRAM slots (2400 payload bytes each; a longer frame keeps its original length and is truncated), copies the frame, RSSI, noise floor, channel, a timestamp and the GPS position, and queues the slot. With no free slot or a full queue the frame is counted as dropped.
- **Writer.** A writer task (priority 3, core 1) serializes PCAPNG blocks through a 16 KiB PSRAM stdio buffer: one Section Header Block naming `Hotspotter`, one Interface Description Block with link type 127 (802.11 with Radiotap), then one Enhanced Packet Block per frame. Each packet carries a 16-byte Radiotap header (flags with FCS-included when not truncated, channel frequency, antenna signal and noise) and, when GPS tagging is on and a fix no older than 3 s exists, the Kismet custom option 2989 with PEN 55922 (GPS v1, longitude and latitude as Fixed3_7). It syncs the file every 10 s.
- **Time.** Packet timestamps are anchored to UTC once, when the clock first becomes valid, and then advance on the monotonic timer, so a later clock correction cannot reorder packets. Recording waits until that anchor exists.
- **Segments.** Files are `/sdcard/captures/drive-NNNNNNNN.pcapng`, numbered after the highest number on the card. A segment closes at the size limit (4-128 MiB, default 16) and a new one opens. Before opening one, the oldest segments are deleted until fewer than the segment limit (4-256, default 64) remain and the card has the segment size plus 64 MiB free. The open segment is never deleted. Retention does not consider whether a segment was uploaded.
- **States.** Off (setting), Waiting (no card, or no valid clock yet), Recording, Paused (a Home is present and **Pause at Home** is on, or the station is connecting or connected for any client), and Error (a write failed; retried after 30 s). The segment stays open across a pause and closes when capture stops entirely.
- **Status.** Counters of frames seen, saved and dropped, management/data/control counts, a 60-second per-second rate history and per-channel counts over the same window feed the Capture view. Settings persist in the internal store as `capture/settings`.
- **Upload hand-over.** `capture_service_rotate()` closes the open segment on request, so an upload can send everything recorded so far; recording continues in a new segment.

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

Responsibilities:

- **bsp/** — fixed T-Deck Plus wiring, board controllers, physical facts;
- **services/** — semantic capabilities such as Wi-Fi scan/station connection, GPS, storage, display, touch/gestures, keyboard/trackball, connectivity arbitration, probing, profiles, updates, time, capture, journals, Home presence, upload, and serial control;
- **core/** — product-agnostic events, logging, scheduling, and common data structures; normalized input and completed gesture events are published here in addition to their queue APIs;
- **ui/** — the LVGL port, the application shell, the theme and widget kit, presentation models, and the five views;
- **product/domain** — characterization engine, observation/session policy, network/profile model, and persistence adapters.

Domain/application code does not configure GPIO, SPI, I2C, UART, display/touch controllers, or Wi-Fi internals directly. Services expose semantic operations rather than ESP-IDF peripheral handles.

### Main loop

`app_main` starts serial control first (so services can register commands as they start), then the platform services, the LVGL port and the UI shell, then confirms a pending OTA image. The main task then loops every 5 ms: `platform_poll()` (input, gestures, display idle, display, GPS, battery, storage, characterization, connectivity, updates, sightings, breadcrumbs, capture, Home, upload), `serial_control_poll()`, `ui_shell_poll()` and `lvgl_port_poll()`. FreeRTOS runs at 1 kHz so the 5 ms delay is exact. Work that blocks (TLS, SD writes of captures and logs, OTA download) runs on its own task.

## T-Deck Plus platform direction

Hotspotter targets one board profile: **LILYGO T-Deck Plus / ESP32-S3**.

RFScout-style runtime board fingerprinting is not implemented or required for the single supported board. Fixed physical facts remain isolated behind the BSP.

The display and SD card share one SPI host. The BSP owns a recursive whole-operation bus lock for that shared resource: the display service holds it for a complete present until its DMA completes, and the storage service and the encrypted volume driver hold it for every SD filesystem/raw operation and sector transfer. This prevents an SD command from starting while display DMA still owns the bus. A present that cannot obtain the bus within 250 ms is skipped; the framebuffer still holds the pixels, and the panel catches up at the next present of that area or the next full present.

Implemented reusable capabilities include the 320x240 display, GT911 touch with runtime recalibration, keyboard, five-way trackball with center-hold global input lock, GPS/NMEA with GPS-fed UTC, Wi-Fi scanning/sniffing/station association, encrypted SD storage, internal configuration storage, battery telemetry, USB Serial/JTAG control, and external PSRAM.

## Memory policy

The characterization working set, history runtime index, UI history/group arrays, LVGL objects, the display framebuffer, the log buffer, Wi-Fi scan storage, the OTA acquisition catalog buffer, the capture slot pool and write buffer, the upload worker's scratch and 256 KiB batch body, the sightings tables, and the serial command queue use external PSRAM, primarily through the owner-managed memory service or explicit `MALLOC_CAP_SPIRAM` allocations. The characterization working set grows dynamically rather than imposing a fixed retained-AP ceiling; PSRAM exhaustion may force recycling of an inactive departed entry.

LVGL uses a custom allocator (`CONFIG_LV_USE_CUSTOM_MALLOC`) that `lvgl_port.c` maps to PSRAM, so widget trees do not consume internal RAM. Its 30-row partial draw buffer stays in internal RAM for rendering speed, falling back to PSRAM if internal RAM is short.

`sdkconfig.defaults` moves other large consumers out of internal RAM: mbedTLS allocates in PSRAM (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`), Wi-Fi and lwIP buffers try PSRAM first (`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`), and 64 KiB of internal RAM is reserved from `malloc` (`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL`) so SD DMA bounce buffers remain available during a concurrent TLS upload. The TCP send buffer is 32 KiB for sustained capture uploads. SoftAP and enterprise Wi-Fi support are disabled.

Internal RAM remains preferred for task stacks, driver/RTOS state, latency-sensitive state, DMA/peripheral-constrained buffers (the display DMA buffer, the encrypted volume's 4 KiB sector buffer and its AES IV block), and genuinely small fixed metadata. The current update service still retains a fixed 32 KiB catalog working copy plus its materialized build table as static service state, and cJSON uses its configured/default allocator rather than the owner-managed memory service; this is documented as a current limitation in [Firmware updates](apps/UPDATES.md) and tracked for cleanup in [Roadmap](ROADMAP.md).

Avoid large automatic stack objects. The main task, which runs the LVGL UI, characterization orchestration, OTA catalog parsing, serial control handlers, and cJSON/float formatting, is configured with a 12 KiB stack. The upload worker has 8 KiB, the capture writer 4 KiB, and the serial line reader 2.5 KiB. Public APIs make ownership/lifetime explicit.

## UI boundary

The UI is a projection of service state. The data path and action path are intentionally service-oriented:

- list/detail pages obtain AP rows from the characterization service and durable rows from the history adapter;
- the UI does not consume raw `wifi_service` records;
- status color, eligibility, security label, profile/user-added state, current-observation state, and pending state are service-owned semantics;
- **Check** and **Recheck this access point** call the characterization service request API;
- the service decides whether credentials/policy allow the request and owns all association/probe work;
- capture, upload, Home, storage and update pages call their services and show their status snapshots.

Presentation retention is intentionally separate from observation truth: the characterization service marks whether a BSSID is currently observed and retains last-observation time/location metadata, while the UI may keep a recently absent row visible according to persisted time/distance thresholds. A retained row is not currently observable for queueing, connectivity selection, RSSI truth, or location evidence.

Exact user-facing behavior belongs in [Nearby](apps/NEARBY.md), [Hotspots](apps/HOTSPOTS.md), [Capture](apps/CAPTURE.md), [Sync](apps/SYNC.md), and [System](apps/SYSTEM.md) (with [Firmware updates](apps/UPDATES.md)).

The UI must not independently decide status colors, characterize networks, or manipulate credentials, journals or storage directly.

### LVGL port

`ui/lvgl_port.c` connects LVGL 9 to the platform services:

- **Display.** One RGB565 display in partial render mode. The flush callback writes each rendered area into the display service's logical framebuffer and, when the panel is on, presents just that area. While the panel is off or in low power only the framebuffer is updated; the wake presents it whole. LVGL refreshes every 20 ms (`CONFIG_LV_DEF_REFR_PERIOD`).
- **Pointer.** Reads calibrated samples from the touch service. A press that began while the display was waking is ignored until it is released, and touches are ignored while the input lock is on. Serial control can inject a press-move-release gesture, which takes precedence over the panel.
- **Keypad.** A 32-entry key queue that the shell fills with LVGL keys (focus next/previous, left/right, Enter, Backspace, characters); each key is delivered as a press and a release.
- **Memory.** The PSRAM allocator described in [Memory policy](#memory-policy).

### UI shell and input

`ui/ui_shell.c` owns the screen layout and routes input:

- **Layout.** A 22-pixel status bar, a content area, and a 40-pixel dock with the five views: Nearby, Hotspots, Capture, Sync and System. Views are built once at start and shown or hidden; each refreshes about four times a second while visible, and the status bar twice a second.
- **Pages.** Detail pages are pushed over the content and dock, up to six deep. Each has a header with a Back button, a title and optional action buttons, and its own LVGL focus group. Popping is deferred to the next poll, so a page can close itself from its own callbacks. Showing a view closes every page.
- **Toasts.** Short messages above the dock for about 2.6 s.
- **Status bar.** Clock (local time), page or view title, and icons: input lock, Home present, upload running, capture state, GPS, SD card and battery.

Input arrives from the input service as normalized events and is translated into LVGL keys for the active focus group:

| Input | Effect |
| --- | --- |
| Trackball up / down | Focus the previous / next widget |
| Trackball left / right | Adjust the focused stepper, slider or text cursor; otherwise switch to the previous / next view (wrapping). On a page, left goes back and right does nothing |
| Trackball click | Activate the focused widget |
| Trackball hold 0.8-2 s, release | Back: close the top page, or from a view other than Nearby show Nearby |
| Trackball hold 2 s | Toggle the global input lock (no other action) |
| Keyboard `1`-`5` | Show that view (only when no page is open and no text field is focused) |
| Keyboard Enter | Activate the focused widget, or submit a text field |
| Keyboard Space | Activate the focused widget; a space in a text field |
| Keyboard Backspace | Delete in a text field; otherwise Back |
| Other printable keys | Type into the focused text field; in the Hotspots view, start filtering |
| Touch | LVGL handles taps, scrolling and the dock directly |

The input service owns a session-only global input lock toggled by the two-second center hold. While locked, keyboard and trackball events are not queued, the pointer reports no touch, and the shell routes nothing; physical activity still reaches display idle so any input can wake the display. A wake press is consumed before normal interaction, and the lock/unlock hold itself does not leak through as another action. The shell shows a toast and the **LOCK** status icon when the lock changes. The gesture service still normalizes completed touch gestures and publishes them on the event bus; the LVGL UI does not use them.

### Visual identity

`ui/ui_theme.c` provides one palette and widget kit for every view: dark blue-grey surfaces (`0x0A0F14` background, `0x141C25` cards), light text, and saturated accents used sparingly for text, dots, pills, stripes and small indicators: green for verified, yellow for limited or attention, red for errors and recording, blue for activity and focus, purple for Home, orange for capture errors. The widgets are cards, pills, buttons, key/value rows, steppers (which also take trackball left/right), switch rows, signal bars and status dots, in Montserrat 12-28. Focus is a blue outline.

Burn-in mitigation belongs to the reusable display layer. The logical framebuffer remains a stable 320x240 coordinate space while presentation moves through a deterministic one-pixel nine-position pattern every 30 seconds. The display service schedules the re-presentation even for otherwise static screens; newly exposed edge pixels are black. A partial present applies the current shift, and falls back to a full present when the shift moved since the last full frame.

Screen-off is fail-dark. The backlight is disabled before panel display-off/sleep is attempted, and a panel low-power failure must not restore brightness to a retained static image. The retained logical framebuffer is presented again only when the display is explicitly woken.

The **Display & lists** page exposes the display policy owned by `display_idle` (active brightness, dim timeout, screen-off timeout), persisted by `display_idle` through `persistent_store`; the UI only edits the owning service's policy. The same page exposes UI-owned Nearby-list retention thresholds for elapsed time and distance since the last real observation.

## Serial control

`services/control/serial_control.c` accepts line commands on the USB Serial/JTAG port, which is also the console. It installs the USB Serial/JTAG driver with a 256-byte receive and 1 KiB transmit buffer; a small reader task collects lines up to 159 characters into a six-line PSRAM queue, and `serial_control_poll()` runs them on the main task, so a command has the same rights and constraints as a UI callback. Replies go through the console with the `hs> ` prefix; `serial_control_write_raw()` writes bulk output (the screen dump) straight to the port so it cannot interleave with buffered console text. Services register their own commands (up to 48) when they start. The command set and recipes are in [SERIAL_CONTROL.md](SERIAL_CONTROL.md); `CONFIG_HOTSPOTTER_SERIAL_CONTROL` builds it out.

Injection uses the same paths as real input: `key` and `type` call `input_inject()`, which counts as user activity and is dropped while the input lock is on; `tap` and `swipe` call `lvgl_port_inject_touch()`. Both wake the display first, so the wake does not consume the injected input.

## Security and privacy

- Never log credentials, tokens, or secret profile material. The upload service logs the token fingerprint, never the token.
- Secrets do not belong in AP/history tables or on the SD card. The upload token and the SD keys live only in the internal store.
- Persistent history is location-sensitive data; the latest public egress IP can also be account/location-correlatable metadata, and the stored gateway MAC is a hardware identifier of the visited network's router.
- The breadcrumb journal is a raw GPS trace, and capture segments hold every frame the radio heard, including other devices' addresses, probe requests and unencrypted payloads, tagged with position. The SD card is encrypted so a lost card does not expose them; they leave the device only through an enrolled RFScoutWeb upload.
- Probes target configured, known-purpose endpoints and generate minimum necessary traffic. Uploads go only to the configured `https://` endpoint, with certificate validation.

## Documentation ownership

- README.md: current product anchor and documentation map.
- docs/ARCHITECTURE.md: implemented shared boundaries/invariants.
- docs/CHARACTERIZATION.md: implemented characterization behavior/policy.
- docs/SERIAL_CONTROL.md: the serial command set, replies and recipes.
- docs/apps/*.md: implemented user-facing view behavior and current limitations.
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

The embedded updater separates catalog selection, HTTPS acquisition, and image installation. The normal check path considers only newer published non-prerelease releases using semantic-version ordering. The explicit build browser exposes every compatible entry retained in the Pages OTA catalog, including current main, open PR candidates, prepared drafts, prereleases, and published releases; exact-build installation does not pretend candidate identifiers participate in SemVer ordering. The installer streams into the inactive OTA partition, verifies the downloaded SHA-256, validates ESP-IDF application metadata/project identity, re-reads flash and verifies the stored image hash, and marks the verified slot as the next boot target. The update service then exposes a brief validated-success state before transitioning through a short rebooting state and restarting, so the UI can show the successful verification. Leaving the **Firmware updates** page does not cancel a check or an install; the UI has no cancel control.

ESP-IDF rollback is enabled. A newly booted OTA image remains pending until mandatory startup initialization, the LVGL port and the UI shell succeed and Hotspotter calls the OTA confirmation hook. A reset/crash before confirmation causes ESP-IDF rollback. The current project baseline does not enable Secure Boot, signed-app enforcement, or flash encryption; OTA authenticity therefore ultimately relies on the HTTPS/publication channel rather than a device-anchored firmware signing key.

## Connectivity arbitration

Hotspotter does not use a multi-application foreground/session framework, so shared radio ownership is handled by a product-general **connectivity service**.

Service consumers request a connectivity capability rather than directly taking ownership of Wi-Fi. There are three clients: characterization, firmware update and upload. The connectivity service grants the station to the highest-priority requesting client and selects its network.

Client priority:

1. **Upload** (300) — an explicit or Home-triggered action holds the radio over everything else;
2. **Update** (20, or 120 when marked visible);
3. **Characterization** (10, or 110 when marked visible).

No consumer currently marks itself visible, so the order is upload, then update, then characterization.

Network selection:

- characterization always names its target BSSID;
- an upload started for a Home names the Home BSSID that was heard; the target needs no characterization status, only a matching profile when secured;
- an update, or a manual upload, uses the best currently visible validated **green** AP: user-added networks first, then stronger characterization status, then RSSI. Yellow means unrestricted outbound connectivity has not been established and is not used for firmware updates or uploads.

A request for a target that is not in the current AP model reports **unavailable** at once; a target that cannot be joined reports **failed**. While another client is connecting or connected, characterization does not start new scans or characterization work; when the other client has no usable candidate, passive scanning continues so discovery can still make progress. Packet capture pauses whenever the station is connecting or connected, for any client.

Visibility is a semantic signal supplied by presentation/navigation state, not a direct permission to manipulate hardware. The connectivity service remains the sole owner of station-selection policy and Wi-Fi ownership arbitration.

## RFScoutWeb upload

`services/upload/upload_service.c` sends what the SD card holds that the configured RFScoutWeb server has not acknowledged. One run at a time; the main task owns the run, and a worker task (8 KiB stack, priority 3) owns every SD read, every HTTP request and its PSRAM buffers. The worker reports through a lock-protected status copy that the Sync view and serial control read.

### Run

1. **Network.** The run requests the upload client from the connectivity service (a named BSSID for a Home run, the best verified network otherwise). It fails the attempt after 3 s without any candidate in range or 45 s without a connection.
2. **Home check.** An automatic run verifies the joined network against the Home's recorded gateway evidence (see below). A mismatch ends the run as **Not this Home**, with no retry.
3. **Clock.** With no valid clock, the run starts an SNTP sync against `pool.ntp.org` and waits up to 20 s. Records and receipts need real time.
4. **Worker.** Enrolls, then sends each enabled source in this order: Hotspots, Sightings, Track, Captures, Logs. Record batches share one kept TLS connection; each capture goes on a fresh one. The first failure ends the attempt; the next attempt resumes from the cursors.
5. **Outcome.** Done, a retry, or a final failure. A lost connection (8 s without it) abandons the attempt. Failed attempts are retried after 15, 30, 60, then 120 s, up to 8 attempts in all. Revoked and conflict answers end the run without retry.

The source set and endpoint are fixed when a run starts; changes apply to the next run. HTTP requests time out after 15 s idle (180 s while the server parses a capture), the connect and TLS handshake after 8 s, and every blocking read is sliced to 1 s so **Stop** reaches the worker promptly.

### Enrollment

The device has a 32-byte random token, created on first start and stored in the internal store as `upload/token`. Its **fingerprint** is the first 8 bytes of SHA-256 over the token's hex text, shown as `xxxx-xxxx-xxxx-xxxx`. The device ID is `hotspotter-` plus the 12 hex digits of the base MAC.

Each attempt first posts `{"device_id","token","nickname":"Hotspotter"}` to `{endpoint}enroll` ("knock and approve"). The answer decides the run:

- `approved` with a 32-hex-digit `enrollment_id`: send;
- `pending`: the run ends as done with **Waiting for approval - fingerprint …**; an administrator compares the fingerprint and approves the device on the server, and the next run sends;
- `revoked`, HTTP 409 (conflict: an administrator must remove the pending entry) and HTTP 503 (too many pending enrollments) are reported as such.

The device does not poll for approval; a new run is needed. The last enrollment state, last success time and counts persist as `upload/last`, tied to the endpoint they came from.

### Records

Record sources are JSON Lines files. Each line is translated by `upload_record.c` into a schema 3 RFScoutWeb record (`seq`, `type`, `utc`, `lat`, `lon`, `bssid`, `ssid`, `rssi`, `raw`) and posted in batches of up to 128 records and 256 KiB to `{endpoint}v1/records` with `Authorization: Bearer <token>`. A batch counts only when the server answers 200 with a numeric `accepted`.

| Source | Files | Record types |
| --- | --- | --- |
| Hotspots | `/sdcard/history/hotspotter.jsonl` | `hotspot_characterization` (status, RSSI, validation time, network: gateway, netmask, DNS, gateway MAC, public IP, colo) and `hotspot_location` (a location backfill; skipped without a position) |
| Sightings | `/sdcard/sightings/sightings-NNNNNNNN.jsonl` | `hotspot_observation`; the line itself is `raw` |
| Track | `/sdcard/breadcrumbs/breadcrumbs-YYYY-MM-DD.jsonl` | `breadcrumb`; lines without a position are skipped |
| Logs | `/sdcard/logs/hotspotter-NN.log`, ordered by the sequence on each file's first line | `log` |

`seq` is `epoch << 51 | tag << 48 | (file key & 0xFFFF) << 32 | line`, so the server can discard duplicates. Integer fields are written as integer literals. A line longer than the 8 KiB read buffer, or one that is not a JSON object, is skipped; a line that fails to parse is skipped only when internal memory is not low, because cJSON cannot tell a malformed line from a failed allocation. Each stream stops at the size its newest file had when the stream began, so lines appended during the run, including the run's own log lines, wait for the next run.

### Captures

Closed capture segments without a matching receipt are streamed, oldest first, to `{endpoint}v1/import-pcap` as `application/octet-stream` with an `X-Filename` header, while the device computes their SHA-256. Before listing, the worker asks the main task to rotate the capture, so the segment that was open is sent too. A capture counts as delivered only when the server answers 200 (or 422: archived but not parsed) with an `archived_as` equal to that SHA-256. A segment that changed size since it was listed waits for the next run.

### Bookkeeping

All upload bookkeeping lives on the SD card in `/sdcard/upload`, never the token:

- `source-N.id`: a random identity per record source. A new identity gives that source a new seq epoch; it is renewed when the files under a cursor were removed, restarted or replaced (detected by a hash of the first 256 bytes).
- `ds-<key>.set`: one **dataset** per server, keyed by endpoint, device ID, token and enrollment ID. A new approval, a changed endpoint or a wiped server starts every source and capture over. Up to 8 datasets are kept; the least recently used are pruned.
- Cursors (file, line and byte offset per source) and capture receipts (number, size and modification time of each delivered segment), each in two alternating checksummed slots.

A formatted or replaced card therefore starts every source again under new epochs.

## Home networks and automatic upload

`services/home/home_service.c` keeps up to 4 Homes in the internal store (`home/networks`, `home/settings`) and polls once a second.

- **Marking.** Marking a network takes every retained BSSID of that SSID/security, the gateway/netmask and gateway MAC of the latest characterization, a last-observed location, and the current GPS fix when it is no older than 10 s. Marking the network the device is at counts as this visit's arrival.
- **Presence.** A Home is present while the station is joined to one of its BSSIDs, or while a currently observed AP of the same SSID/security at -85 dBm or stronger is either one of its listed BSSIDs or confirmed by a fresh GPS fix within 300 m of the Home's location. A fresh fix more than 300 m away rules the Home out (the GPS veto). Without a fresh fix, only listed BSSIDs count.
- **Leaving.** The Home counts as left 90 s after its last sighting. Coming back within five minutes of leaving is the same visit.
- **Automatic upload.** On a new visit, with **Upload at Home** on (default) and no run active, the service starts one automatic upload targeted at the strongest Home AP heard. A battery floor (default 20%, 0 to 90) delays it while the charge is below the floor, unless the pack reads 4.15 V or more (charging or full). One run is started per visit, whatever its outcome. Leaving the Home stops an automatic run that is still active.
- **Verification.** Once joined, the gateway and netmask, and the gateway MAC when the ARP cache has it, must match what the Home recorded. Missing evidence never fails. On a match, the joined BSSID is learned (the oldest is dropped beyond 12), and any evidence the Home lacked is recorded.
- **Capture.** With **Pause at Home** on, capture pauses while a Home is present.

## Storage model

Hotspotter intentionally separates internal device configuration from removable historical data.

### Internal LittleFS

The internal `storage` partition is mounted as LittleFS and exposed through a general atomic `persistent_store` record abstraction (`system_store_read`/`system_store_write`). On initial mount registration returning `ESP_FAIL`, the current recovery policy formats the internal LittleFS partition and retries the mount; that recovery erases profiles, touch calibration, display policy, Nearby-list retention, capture, Home and upload settings, the upload token, and the SD card keys, after which the encrypted card can no longer be read and is formatted. Higher layers build on the store abstraction:

```text
LittleFS
  -> persistent_store      atomic logical-key byte records
     -> profile_service    owns profile schema and JSON serialization
     -> sd_crypt           "sd.keys": key-wrapping and header-MAC keys
     -> upload_service     token, endpoint, sources, last result
     -> home_service       Homes and settings
     -> capture_service    capture settings
     -> display_idle, touch, ui_model   their own small records
```

Credentials and user-added network profiles live here as JSON profile data owned and serialized directly by `profile_service`. Profiles are optional user data: an unreadable or incompatible profile record does not stop boot. `profile_service` preserves the raw record under a separate quarantine key, logs the failure without logging its contents, and starts with no profiles. Each profile has a stable profile ID, SSID, security mode, password, and user-added flag. Matching is currently performed against observed SSID/security; the SD characterization journal does not store a profile reference. Passwords/PSKs do not belong on the SD card.

### SD card

The SD card is the home for larger/historical product data, all of it inside the encrypted volume:

| Path | Owner | Content |
| --- | --- | --- |
| `/history/hotspotter.jsonl` | characterization history | Append-only green/yellow characterization journal |
| `/sightings/` | sightings | Eligible-AP sighting segments |
| `/breadcrumbs/` | breadcrumbs | Daily GPS tracks |
| `/captures/` | capture | PCAPNG segments |
| `/logs/` | log_writer | 100-slot ring of 4 MiB JSON-line logs, with a 64 MiB free-space reserve |
| `/upload/` | upload | Source identities, datasets, cursors, receipts |

Completed green/yellow characterizations that cannot be appended immediately are retained as ordered PSRAM-backed pending history records containing the original validation timestamp, network configuration, RSSI, status, and GPS snapshot; the characterization service flushes them once the history journal becomes available.

Initial card absence recovers on later insertion: the storage service retries the mount every 3 s. Loss of previously mounted media is latched to protect open files; the System view then asks for a reinsert and a restart.

This separation means removal or corruption of the SD card does not erase user credentials/configuration, while the SD card never holds the credential document, the upload token or its own keys.

### Encrypted SD card

`services/storage/sd_crypt.c` registers a FatFs disk driver that encrypts every SD sector below the filesystem, and `services/storage/sd_volume.c` holds the card header layout and the mount decision. Reading the card in a PC no longer works by design: without this device's internal keys the card is unreadable. Use `sd` serial commands or an upload to get data off it.

- **Cipher.** AES-256-CBC-ESSIV per 512-byte sector. The data key is 64 bytes: a sector key and an IV key. Each sector's IV is its card sector number, as a 128-bit little-endian block, encrypted with the IV key. The driver moves up to 8 sectors per SD transaction through one internal DMA buffer and encrypts or decrypts in place with the hardware AES.
- **Device keys.** Two 256-bit keys in the internal store record `sd.keys`: a key-encryption key and a header MAC key, created on first use. If the record exists but cannot be read or is not ours, no new keys are invented and the card is not touched.
- **Header.** Card sector 0 holds the primary header and the card's last sector the backup; the FAT volume lies between them. Each header carries a magic, a layout version, a random card ID and the data key wrapped with AES Key Wrap (RFC 3394, `CONFIG_MBEDTLS_NIST_KW_C`), sealed with an AES-CMAC over every byte before it. Headers are written once, at format time.
- **Mount rule.** Both copies are read and classified. Any copy that verifies mounts (the backup when only it verifies). A copy that could not be read gives no evidence, and the mount fails and is retried later; the card is never formatted on a read error. A header from newer firmware is refused and left alone. When both copies were read and neither verifies, because the card has no Hotspotter header or was formatted by another device or with lost keys, the card is erased and formatted with a fresh data key: a FAT volume (FatFs picks the type for the card size) with 16 KiB allocation units, headers written last so an interrupted format is redone at the next mount. A verified card whose FAT does not mount is reported, never formatted.
- **Conversion.** Before formatting a card with no Hotspotter header, the storage service mounts it as a plain FAT volume and keeps up to 8 MiB of `/history/hotspotter.jsonl` in PSRAM, then writes it into the new encrypted volume. Nothing else on the card is kept.
- **Erase and re-key.** **Erase SD card** in System stops the log writer, emits a storage-lost event, unmounts, formats the card with a new data key, and restarts the device so every writer starts clean. Internal settings and credentials are kept.

Every card that is mounted is encrypted; `storage_is_encrypted()` is true whenever a card is available.

## RFScout platform parity

Hotspotter uses RFScout as the reference for mature reusable platform capabilities, but parity is defined by **responsibility and behavior**, not by copying file structure. A capability may live in a different service when that produces a cleaner ownership boundary for Hotspotter.

| RFScout platform concept | Hotspotter equivalent | Disposition |
| --- | --- | --- |
| Runtime board/platform abstraction | Fixed T-Deck Plus BSP | Equivalent responsibility; runtime board discovery is unnecessary while Hotspotter supports one board. |
| Semantic event bus | core/event | Equivalent and extended with monotonic timestamps and normalized input/gesture payloads. |
| Input provider normalization | keyboard/touch/gesture/trackball services | Equivalent for T-Deck hardware; global input lock suppresses UI actions while preserving wake activity. |
| Display framebuffer/low-power control | display + lvgl_port | Equivalent responsibility; LVGL renders into the display service's framebuffer. |
| Global display idle/brightness policy | display_idle | Equivalent responsibility; the service owns and persists its brightness/dim/off policy directly through persistent_store. |
| Battery telemetry | battery | Equivalent for available T-Deck hardware: voltage and estimated SOC. Charger/current/external-power fields are not fabricated. |
| Protective power actions | display-off via display_idle; Home battery floor | Fail-dark display-off and a battery floor for automatic uploads; no automatic device power-off/low-battery shutdown policy is present. |
| Authoritative device time | time_service | GPS/manual sources, UTC formatting, timezone support, and an SNTP client. GPS feeds the service directly; an upload starts SNTP when it needs a valid clock and has none. No comparison between sources is made. |
| Internal durable record storage | persistent_store on LittleFS | Equivalent responsibility. Services own their own schemas/serialization rather than generic config/JSON wrapper layers. |
| SD mount/health/capacity | storage + sd_crypt | Equivalent responsibility, including serialized raw/filesystem I/O, plus an encrypted volume. Initial card absence may recover on later insertion; loss of previously mounted media is latched to protect open files. |
| Asynchronous bounded SD logging | log_writer | RFScout behavior adapted to Hotspotter: buffered JSON-lines, bounded rotating segments, free-space reserve, GPS/time enrichment, and storage arbitration. |
| Owner-aware PSRAM | memory | RFScout app ownership generalized to service/domain owner IDs with allocation statistics and bulk reclamation. |
| Temporary infrastructure Wi-Fi | wifi_service + connectivity_service | Equivalent mechanism plus Hotspotter-specific arbitration and BSSID/profile semantics. |
| Wardriving PCAPNG capture | capture_service | Same block layout (Radiotap, Kismet GPS option) as a background service that rides the scan instead of a foreground app. Wi-Fi only. |
| GPS breadcrumb recorder | breadcrumbs | Daily speed-adaptive track files for RFScoutWeb. |
| RFScoutWeb upload | upload_service | Same enrollment and schema 3 records; Hotspotter sources are history, sightings, track, captures and logs. |
| Base presence and auto upload | home_service | Same presence rules (90 s leave, five-minute same visit, 300 m GPS veto, battery floor). Hotspotter has no app manager, so an arrival does not switch or interrupt anything; it starts a background upload. |
| Serial control | serial_control + serial_commands | Same line protocol shape with the `hs> ` prefix, plus touch injection and screen capture. |
| Passive BLE observation | none | Intentionally excluded; Hotspotter currently needs Wi-Fi observation only. |
| GPS observation | gps | Equivalent T-Deck GPS capability and GPS UTC feed into the shared time service. |
| OTA acquisition/install/rollback | services/update + OTA catalog | RFScout-derived framework retained from project start. |
| System-event history/notification presentation | event bus + SD event logging + toasts | Semantic events and SD event logging are implemented; the shell shows transient toasts; there is no event-history presentation. |
| Persistent device configuration monolith | service-owned settings on persistent_store | Intentionally different. Hotspotter avoids recreating a broad config service when the owning service can persist its own small schema directly. |
| App framework/session/manager/provider orchestration | none | Explicitly excluded for the current single-application product. Connectivity priority replaces only the foreground-resource semantic Hotspotter actually needs. |
| RFScout-specific radio, thermal, surveillance, notification, and feedback services | none | Product/hardware specific and not part of the Hotspotter baseline. |

When RFScout gains a new reusable platform capability, Hotspotter should evaluate the **missing responsibility** rather than mechanically porting the implementation. If Hotspotter already has an equivalent owner, extend that owner instead of adding a parallel abstraction.
