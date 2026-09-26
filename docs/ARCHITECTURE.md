# Hotspotter architecture

This document defines the accepted architectural baseline for Hotspotter. The repository begins documentation-first, so these are contracts to preserve as implementation starts.

The [README](../README.md) is the product anchor. Detailed characterization behavior belongs in [CHARACTERIZATION.md](CHARACTERIZATION.md). Future work and unresolved implementation choices belong in [ROADMAP.md](ROADMAP.md).

## Central design paradigm

The **characterization service** is the product-domain center of Hotspotter. The engine is an internal implementation detail of that service, not an application-global object.

Everything else either:

1. supplies observations/evidence;
2. supplies user policy or identity material;
3. executes actions requested by characterization policy;
4. persists/restores engine knowledge; or
5. presents a curated view of engine state.

The characterization service must not become a god object. Wi-Fi drivers, credential storage, GPS, SQLite, UI rendering, and transport/probe implementations remain independent services/adapters with explicit contracts. Presentation code depends on the characterization service's semantic view contract, not on raw `wifi_service` scan records.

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

Representative **observations** include AP seen/departed, RSSI/security metadata, GPS fixes, association/DHCP/DNS/TLS results, captive-portal detection, and completed characterization attempts.

Representative **commands** include scan, characterize, associate with an available profile, run a minimal probe set, persist history, and update/forget a profile.

Commands do not imply that the engine itself owns their implementation.

## AP, network, and profile abstractions

### Access point

An **AP** is the BSSID-specific radio entity observed over the air. It owns or references:

- BSSID;
- current RSSI/channel/security observations;
- observation-session state;
- geographic bounds/centroid;
- last-seen metadata; and
- AP-specific characterization/history.

BSSID is a strong practical identifier but not a cryptographic identity; it can be duplicated or spoofed.

### Logical network

A **network** groups facts meaningful above one radio, such as SSID, security mode, relationships among BSSIDs, historical usability, and association with a user profile.

### Network profile

A **profile** represents configured/user-supplied knowledge, not observed evidence. It may contain match criteria, a credential reference, known/trusted marker, expected TLS identity, probe policy, and a user label.

Credentials stay behind a credential/profile service. Characterization references profiles rather than owning secrets.

## Characterization state versus attempts

The characterization service keeps a successful characterization separate from later attempt outcomes.

~~~text
characterization.status = GREEN
characterization.validated_at = previous visit

latest_attempt.result = CONNECT_FAILED
latest_attempt.at = now
~~~

A failed recharacterization attempt is evidence; it does not automatically erase prior green/yellow knowledge.

## Eligibility

An AP is eligible for active characterization when:

- the network is open; or
- an applicable profile supplies credentials.

Unknown secured networks are observed passively but are not actively joined.

Credential entry creates/updates a profile and can immediately make an observed AP eligible.

## Observation-session model

Characterization freshness is primarily tied to **observation continuity**, not elapsed time.

Each BSSID has an observation session:

1. first visibility starts the session;
2. scan/GPS observations update current state;
3. short scan gaps do not end the session;
4. absence beyond a configured grace threshold ends it;
5. meaningful GPS movement may accelerate departure determination; and
6. reappearance starts a new session.

For green/yellow APs, remaining continuously observable does not cause periodic active retesting.

Reappearance after an ended session permits a new characterization attempt because the device has left and returned to the AP's observable environment.

Red/uncharacterized eligible APs may retry conservatively while visible because no successful characterization exists yet.

## Probe architecture

Characterization should be layered and traffic-conscious.

The implemented baseline currently provides:

- **association** — authentication/association plus DHCP through the Wi-Fi/connectivity services;
- **basic viability** — one certificate-validated HTTPS request to the product-owned Hotspotter Pages endpoint.

The probe architecture is deliberately extensible and may additionally expose:

- **DNS/TCP decomposition** — separate evidence for name resolution and transport reachability;
- **restriction detection** — captive portal/redirect/restricted-path checks;
- **identity/time** — configured TLS identity checks and GPS/NTP comparison; and
- **policy-specific** — explicit optional endpoints.

The characterization service chooses which level is needed. Probe implementations should be single-flight and should not create unrelated background chatter.

Hotspotter must not enumerate hosts, scan subnets, probe unrelated LAN services, or otherwise behave like a reconnaissance tool.

## Status derivation

Green/yellow/red is derived domain state, not UI state.

The current executable baseline derives:

- **Green**: association/DHCP succeeded and a certificate-validated HTTPS request to the configured Hotspotter endpoint returned HTTP 200.
- **Yellow**: association/DHCP succeeded but the verified HTTPS viability probe did not pass.
- **Red**: no usable characterization has yet been established for the AP.

Dedicated captive-portal classification, decomposed DNS/TCP evidence, and richer restriction reasons remain future work.

Security type, known/profile state, captive-portal knowledge, freshness, and recent attempt errors remain separate attributes/badges.

## Persistence model

Persistent history should use a real embedded datastore rather than flat text. SQLite on SD is the current leading design.

The persistence layer is an adapter beneath the domain model. Characterization code should not contain SQL or depend directly on SQLite row layout.

Expected logical entities include networks, access points, profiles/credential references, characterization summaries, attempt summaries, and geographic aggregates.

### Geographic aggregation

For every valid GPS observation while an AP is visible, maintain:

- minimum/maximum latitude;
- minimum/maximum longitude;
- running centroid/mean;
- observation count; and
- optional representative/best RSSI information later.

The bounds grow with observations, avoiding indefinite storage of every GPS point.

Reported GPS accuracy may be used to expand a fix before updating bounds. Longitude wrapping near +/-180 degrees must be handled explicitly if geographic indexing is implemented.

### Write behavior

The live working set belongs in RAM/PSRAM. Database writes should be batched/transactional rather than performed for every scan.

Natural flush points include characterization completion, observation-session end, profile change, periodic dirty-state checkpoint, and orderly shutdown.

## Platform/foundation boundary

Platform modules should remain product-general. Hotspotter may reuse CaMo platform/runtime abstractions when they provide a durable capability boundary, but product-specific behavior belongs above those services. Do not copy unrelated CaMo application features merely to satisfy implementation convenience, and do not collapse a useful platform abstraction into Hotspotter-specific code just to reduce file count.

### Abstraction discipline

A new abstraction is justified only when it owns a distinct concern, lifecycle, policy, resource, or reusable contract that is not already provided by an existing layer. A wrapper that merely renames, scopes, serializes, or forwards an existing API is not sufficient justification by itself.

Before introducing a new service/layer:

1. identify the missing concept and who owns it;
2. verify that an existing platform/service contract cannot already express it cleanly;
3. state what behavior or policy the new boundary owns;
4. prefer direct composition when the proposed layer would only delegate; and
5. keep data serialization with the service that owns the schema unless multiple independent consumers establish a genuine shared serialization contract.

Abstractions should be introduced from demonstrated need rather than anticipated reuse.

Hotspotter should reuse the clean layering established by CaMo where it fits.

Proposed responsibilities:

- **bsp/** — fixed T-Deck Plus wiring, board controllers, physical facts;
- **services/** — semantic capabilities such as Wi-Fi scan/station connection, GPS, storage, display, touch/gestures, keyboard/trackball, connectivity arbitration, probing, profiles, updates, and time;
- **core/** — product-agnostic events, logging, scheduling, and common data structures; normalized input and completed gesture events are published here in addition to their queue APIs;
- **app/** / **ui/** — reusable lifecycle/input/presentation support if useful;
- **product/domain** — characterization engine, observation/session policy, network/profile model, persistence adapters, and Hotspotter UI.

Domain/application code does not configure GPIO, SPI, I2C, UART, display/touch controllers, or Wi-Fi internals directly. Services expose semantic operations rather than ESP-IDF peripheral handles.

## T-Deck Plus platform direction

Hotspotter initially targets one board: **LILYGO T-Deck Plus / ESP32-S3**.

There is no current need for RFScout-style runtime board fingerprinting. Fixed physical facts remain isolated behind the BSP so alternate hardware can be added later without contaminating domain logic.

Expected reusable capabilities include the 320x240 display, GT911 touch, keyboard, retained trackball/select path, GPS/NMEA UTC, Wi-Fi scanning/station association, SD storage, internal configuration storage, battery/power telemetry, and external PSRAM.

## Memory policy

Large/growable observation/model buffers belong in PSRAM. Internal RAM remains preferred for task stacks, driver/RTOS state, latency-sensitive state, DMA/peripheral-constrained buffers, and small fixed metadata.

Avoid large automatic stack objects. Public APIs make ownership/lifetime explicit.

## UI boundary

The UI is a projection of characterization-service state. The data path and action path are intentionally service-oriented:

- list/detail screens obtain AP rows from the characterization service;
- the UI does not consume raw `wifi_service` records;
- status color, eligibility, security label, known/captive flags, freshness, and pending state are service-owned semantics;
- tapping **Recharacterize** calls the characterization service request API;
- the service decides whether credentials/policy allow the request and owns all association/probe work.

The UI is a projection of characterization/model state. It may sort/filter visible APs, prioritize useful results, show badges/freshness/attempt state, request manual recharacterization, and request profile editing.

It must not independently decide status colors, characterize networks, or manipulate credentials/SQL.

Touch is primary. Keyboard remains supported where useful; trackball plumbing should not be discarded merely because the initial product does not depend on it. The credential editor uses the physical T-Deck keyboard, persists profiles through `profile_service` directly onto the LittleFS-backed persistent store, and immediately hands the AP back to the characterization service. Normalized keyboard/trackball input and completed gestures are also published on the common event bus so future consumers do not require an app-session framework.

### Visual identity

Firmware UI primitives use a shared Hotspotter theme derived from the project logo rather than screen-local colors. Dark charcoal/green surfaces form the base, vivid green is the primary brand/action accent, yellow is reserved for caution/limited-connectivity semantics, and red is reserved for unavailable/error semantics. The web flasher follows the same palette and visual hierarchy.

## Security and privacy

- Never log credentials, tokens, or secret profile material.
- Secrets do not belong in AP/history tables.
- Persistent history is location-sensitive data.
- Prefer aggregate geographic history to indefinite raw GPS traces.
- Probes target configured, known-purpose endpoints and generate minimum necessary traffic.
- TLS expectations should prefer durable identity material such as SPKI/public-key fingerprints where appropriate.

## Documentation ownership

- README.md: product intent/current accepted behavior and map.
- docs/ARCHITECTURE.md: shared boundaries/invariants.
- docs/CHARACTERIZATION.md: characterization behavior/policy.
- docs/ROADMAP.md: future implementation, priorities, open questions.
- docs/GETTING_STARTED.md: contributor ramp-up.
- docs/CODING_STYLE.md: source/interface/documentation conventions.
- CONTRIBUTING.md: contributor checklist.


## Firmware release and OTA architecture

Hotspotter uses one artifact pipeline for browser flashing and in-device OTA.

Release/candidate packaging validates the project name, ESP32-S3 target, 16 MB flash settings, and the expected A/B partition offsets before publishing anything. The package contains a combined clean-install image, an application-only OTA image, SHA-256 metadata, ESP Web Tools manifest, and deterministic archive/checksum material.

GitHub Pages publishes the static browser flasher plus a bounded OTA catalog derived from the same candidate/release inventory. OTA compatibility is defined by the tuple:

- project: hotspotter;
- hardware target: t-deck-plus;
- IDF target: esp32s3; and
- partition layout: ab-v1.

The embedded updater separates catalog selection, HTTPS acquisition, and image installation. The installer streams into the inactive OTA partition, verifies the downloaded SHA-256, validates ESP-IDF application metadata/project identity, re-reads flash and verifies the stored image hash, then marks the verified slot as the next boot target.

ESP-IDF rollback is enabled. A newly booted OTA image remains pending until mandatory startup checks succeed and Hotspotter calls the OTA confirmation hook. As additional T-Deck services become mandatory, that confirmation point must remain after those checks so rollback preserves its intended safety property.


## Connectivity arbitration

Hotspotter does not use a multi-application foreground/session framework, so shared radio ownership is handled by a product-general **connectivity service**.

Service consumers request a connectivity capability rather than directly taking ownership of Wi-Fi. The connectivity service arbitrates competing requests and selects the best currently visible characterized network.

The initial arbitration rules are intentionally simple:

1. a consumer that is currently **visible/foreground** receives a strong priority boost over background consumers;
2. within a connectivity request, networks explicitly added by the user are preferred over opportunistic/open networks;
3. among otherwise equivalent candidates, a stronger characterization result wins;
4. RSSI is the final tie-breaker.

For internet-requiring operations such as OTA, only a validated green characterization is considered suitable. Yellow means unrestricted outbound connectivity has not been established and is not used for firmware updates.

Visibility is a semantic signal supplied by presentation/navigation state, not a direct permission to manipulate hardware. The connectivity service remains the sole owner of station-selection policy and Wi-Fi ownership arbitration.

This replaces the useful part of CaMo's app-foreground orchestration without requiring Hotspotter to adopt a multi-app framework.


## Storage model

Hotspotter intentionally separates internal device configuration from removable historical data.

### Internal LittleFS

The internal `storage` partition is mounted as LittleFS and exposed through a general atomic `persistent_store` record abstraction. Higher layers build on that abstraction:

```text
LittleFS
  -> persistent_store      atomic logical-key byte records
     -> profile_service    owns profile schema and JSON serialization
```

Credentials and user-added network profiles live here as JSON profile data owned and serialized directly by `profile_service`. Each profile has a stable profile ID plus only enough network identity context to match a visible network and map back to the SD-resident network/history dataset. Passwords/PSKs do not belong in the SD characterization database.

### SD card

The removable SD card is the home for larger/historical product data:

- characterization/network/AP database;
- geographic aggregates/history;
- logs and diagnostics; and
- other retained datasets that should not consume internal flash.

The SD-side network/profile relationship stores a stable profile/credential reference, not the secret itself.

This separation means removal or corruption of the SD card does not erase user credentials/configuration, while replacing or exporting the SD card does not expose the internal credential document through the normal history database.
