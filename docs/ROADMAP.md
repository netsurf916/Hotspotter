# Hotspotter roadmap

This is the single authoritative home for **future work, unfinished implementation, release hardening, and unresolved design questions**.

README, Architecture, Characterization, Serial control, and `docs/apps/` describe the implemented baseline. Completed items remain here only when they provide useful phase context; lasting current behavior belongs in those current-state documents.

## Phase 0 - repository foundation

- [x] Add ESP-IDF project skeleton for ESP32-S3.
- [x] Pin CI/release builds to ESP-IDF 6.1.
- [x] Add canonical clang-format 18 configuration and format checker.
- [x] Add GitHub Actions formatting/build CI baseline with ESP-IDF 6.1 candidate builds for eligible main/PR runs.
- [x] Add initial T-Deck Plus BSP/platform services based on CaMo abstractions.
- [ ] Complete broad T-Deck Plus hardware validation for display, touch/input, GPS, storage, battery, and low-power behavior.
- [x] Align reusable platform responsibilities with RFScout where Hotspotter needs them: semantic events, managed PSRAM, SD I/O arbitration/logging, display idle policy, shared time/SNTP, storage, input, GPS, Wi-Fi, OTA, serial control, PCAPNG capture, breadcrumbs, RFScoutWeb upload, and Base-style Home presence; BLE is intentionally excluded.
- [x] Document intentional RFScout exclusions where app orchestration, unsupported hardware semantics, or Hotspotter privacy policy make direct parity inappropriate.
- [x] Add serial control over USB Serial/JTAG with view switching, touch/key injection, screen capture, SD browsing and service commands, plus host tools.

## Phase 1 - passive observation

- [x] Import display/framebuffer implementation from CaMo.
- [x] Import touch calibration + gesture normalization from CaMo, including safe runtime recalibration.
- [x] Import keyboard input and trackball navigation, plus center-hold global input lock semantics.
- [x] Import GPS/NMEA + UTC time foundation from CaMo and feed valid GPS UTC into the shared time service.
- [ ] Add GPS fix-accuracy enrichment where location-quality decisions need more than validity/age.
- [x] Add passive Wi-Fi scan service retaining SSID/BSSID/RSSI/channel/security.
- [x] Omit unresolved hidden SSIDs from the actionable Nearby list and enrich them only from authoritative AP-originated probe responses.
- [x] Add IEEE MA-L/MA-M/MA-S/IAB manufacturer lookup to AP rows and pages.
- [x] Growable PSRAM-backed in-memory AP model keyed by BSSID; service enumeration remains per-BSSID and SSID/security grouping is UI-only.
- [x] Replace the custom renderer with an LVGL 9 touch UI: status bar, five-view dock, page stack with Back, focus groups, toasts, and a shared theme.
- [x] Baseline observation-session tracking with a two-missed-scan grace window.
- [ ] Evaluate GPS distance/accuracy-assisted departure refinement beyond the current scan-miss session rule.

## Phase 2 - characterization service / engine

- [x] Establish characterization service API and semantic AP view boundary.
- [x] Implement characterization command scheduling with visible-BSSID queueing, explicit/manual priority, observation-session grace, and signal-improvement retry gating.
- [x] Baseline eligibility policy: visible named open or credential-backed APs only.
- [x] Single-flight station association workflow.
- [x] Association plus DHCP completion gating.
- [x] Capture DHCP/network configuration evidence: assigned IP, netmask, gateway, and DNS.
- [ ] Decompose the current HTTPS viability result into explicit DNS/TCP/TLS evidence where useful.
- [x] Baseline certificate-validated HTTPS viability probe.
- [x] Baseline green/yellow/red derivation.
- [ ] Captive portal/restriction characterization (the view model's `captive_portal` flag is never set).
- [x] Implement aggressive signal-driven same-session retries: first automatic attempt at >= -80 dBm, then retry only after >= +4 dB RSSI improvement from the most recent failed automatic attempt.
- [x] Replace the fixed 5-second scan cadence with 200 ms/channel passive sweeps followed by a 2.8-second nominal characterization phase.
- [x] Route manual check requests through the characterization service API.
- [x] Preserve prior in-memory green/yellow after transient recharacterization failure.
- [ ] Show a preempted attempt as **Paused** for every connectivity client, not only firmware updates.

## Phase 3 - profiles and identity

- [x] Add connectivity arbitration service with client priority.
- [x] Prefer user-added networks when selecting an internet connection.
- [x] Add RFScout-style stable release checks.
- [x] Add explicit compatible build browsing/install for main, open PR candidates, drafts, prereleases, and releases.
- [x] Stream OTA firmware into the inactive slot with SHA-256/image/readback validation, commit, and reboot.
- [x] Confirm pending OTA images after mandatory startup checks so ESP-IDF rollback remains meaningful.
- [ ] Add a cancel control for a firmware check or install, or decide that none is wanted.
- [ ] Move the update service's 32 KiB catalog working copy and materialized build table out of fixed internal RAM or otherwise reduce/justify the retained internal-RAM footprint; review cJSON allocation behavior at the same time.
- [ ] Decide and document the pre-1.0 firmware-authenticity/storage threat model, including whether to enable Secure Boot/signed-app enforcement and flash encryption. Flash encryption would also protect the SD card keys, the upload token and saved passwords in LittleFS.
- [ ] Hardware-validate OTA success, cancellation, interrupted transfer, verification failure, and rollback behavior.

- [x] Network profile service with stable profile IDs and service-owned JSON schema.
- [x] Credential storage in internal LittleFS.
- [ ] Add stable profile references to SD-side network/history schema if the product needs that relationship.
- [x] Credential entry UI for observed secured APs, masked with a show toggle.
- [x] Saved-password and Home markers in the Nearby list.
- [ ] TLS expectation model, preferably SPKI/public-key identity where appropriate.
- [x] GPS UTC bootstrap/reference through the shared time service.
- [x] Use SNTP when an upload needs a valid clock and has none.
- [ ] Define policy for comparing network/SNTP time with GPS time, and for SNTP outside uploads.

## Phase 4 - persistent history

- [x] SD-hosted append-only JSON Lines characterization journal with explicit format versioning.
- [x] Replay durable JSONL history into a growable PSRAM-backed runtime index.
- [x] Characterization-owned persistence adapter keeping filesystem/journal details below domain logic.
- [x] Deferred ordered dirty-state flush: failed/unavailable history writes are queued in growable PSRAM and retried when the history journal becomes available.
- [x] Rehydrate matching historical green/yellow characterization for observed APs, including after late SD insertion.
- [x] Persist only meaningful green/yellow BSSID history; keep passive-only/red noise transient.
- [ ] AP/network relationship schema.
- [ ] Attempt summary schema, including durable failed-attempt outcome/counts without overwriting last validated green/yellow.
- [x] Network-configuration epoch schema for SSID/security/netmask/gateway/DNS, excluding assigned-client-IP churn from material revisions.
- [x] BSSID-level centroid-sum aggregation for successful characterization samples.
- [x] Reset/isolate geographic aggregation when SSID/security or material network configuration starts a new history epoch.
- [ ] Add geographic bounds/accuracy-aware aggregation if needed.
- [x] Encrypt the SD card (AES-256-CBC-ESSIV below FatFs, keys in internal flash, MAC-sealed header and backup), carrying a plaintext card's history across the conversion.
- [ ] SD loss/reinsert recovery: remount a reinserted card without a restart, and resume capture, journals and logs on it.
- [ ] JSONL journal compaction/retention policy.
- [ ] Show live access-point evidence from the in-memory characterization when the SD history has no record (for example without a card).

## Phase 5 - travel UX

- [x] Establish a shared Hotspotter firmware visual theme.
- [x] Add reusable 30-second one-pixel display wander and fail-dark screen-off behavior.
- [x] Sort grouped Nearby rows observed-first, then by status, with RSSI tie-breaking after UI grouping.
- [ ] Configurable sorting: RSSI, status, known, last success, etc.
- [x] Configurable UI retention by time and distance since last observation.
- [x] Settings for active brightness and dim/off timeouts.
- [x] Session-only global input lock with wake-only behavior while locked and a visible LOCK indicator.
- [x] Per-BSSID live and historical pages with retained network configuration, validation metadata, public egress/colo, location centroid, and explicit recheck on live eligible BSSIDs.
- [x] Type-to-filter in Hotspots.
- [ ] Extend AP pages with richer freshness/recent-attempt context beyond the currently retained successful evidence.
- [ ] Show historical result while new-session characterization is pending.
- [ ] Recent-attempt failure indicator that does not overwrite historical green/yellow.
- [ ] Profile management list (per-network forget via an empty password is implemented).
- [x] Make profile save/remove transactional in memory so a persistent-store write failure cannot leave RAM diverged from LittleFS.
- [ ] Propagate/present persistence failures for UI-owned Nearby retention settings instead of silently keeping session-only changes when the LittleFS write fails.
- [ ] Decide whether automatic internal-LittleFS format-on-mount-failure is the desired long-term recovery policy. It now also deletes the SD card keys, the upload token and Homes, so the encrypted card is formatted on the next mount; if retained, provide clear user-visible data-loss/recovery semantics.
- [x] Hotspots view for durable yellow/green BSSID history with validation and aggregate location detail.
- [ ] Optional broader/coarse location-history visualization beyond the hotspot list.

## Phase 6 - field capture and sync

- [x] Background PCAPNG capture of management, data and control frames during passive scans, with Radiotap, the Kismet GPS option, size-capped segments, retention, pause while joined and at Home, and a dashboard.
- [x] Sightings journal of eligible APs with a 50 m movement gate.
- [x] Daily GPS breadcrumb track with speed-adaptive sampling.
- [x] RFScoutWeb upload: knock-and-approve enrollment with token fingerprint, schema 3 records from history, sightings, track and logs, captures confirmed by SHA-256, per-source cursors on the card, retries, source toggles and endpoint editing.
- [x] Home networks with presence detection, gateway verification, BSSID learning, battery floor, and one automatic upload per visit.
- [ ] Poll the enrollment state on the device while approval is pending, so an approved device uploads without a second manual run.
- [ ] Retry an automatic Home upload within the same visit when it could not start, gave up, or waited for approval.
- [ ] Upload-aware capture retention: prefer deleting segments that were already delivered.
- [ ] Breadcrumb retention, and settings to turn the track off or pause it at Home.
- [ ] Keep sightings that arrive while no card is mounted instead of dropping them.
- [ ] Capture modes beyond riding the scan, such as staying on one channel.
- [ ] Hardware-validate capture drop rates, encrypted SD throughput during capture and upload, and long-run card behavior.

## Open policy questions

- How many failed recharacterizations across later sessions should eventually expire/demote an old green/yellow result?
- Should the baseline two-missed-scan grace window be tuned or made configurable?
- How should GPS distance and reported accuracy accelerate departure detection?
- After hardware testing, should the -80 dBm first-attempt floor or +4 dB failed-retry improvement gate be adjusted?
- After hardware testing, should the 200 ms/channel dwell or 2.8-second characterization window be adjusted, now that capture also depends on the dwell?
- How much attempt history should be retained versus aggregated?
- Should GPS bounds be literal observation bounds, accuracy-expanded bounds, or both?
- What retention/aging rules should bound long-term history growth?
- Should Hotspotter supplement the Cloudflare HTTPS viability check with a plain-HTTP known-response probe for deterministic captive-portal detection?
- How should rotating infrastructure BSSIDs be grouped without over-merging unrelated networks?
- Should a card without this device's header be formatted only after confirmation, rather than at once?
- Should Hotspotter capture BLE advertisements alongside Wi-Fi frames, or stay Wi-Fi only?
- Should a manual upload be allowed over a yellow network or a Home that is not green?
- What later role, if any, should Meshtastic play?

## Non-goals for the baseline

- LAN host discovery.
- Port scanning.
- Subnet enumeration.
- Automated probing of secured networks without user-supplied credentials.
- Transmitting during capture (deauthentication, probing, injection).
- Continuous periodic recharacterization of stable green/yellow APs.
- Treating SSID as a secure identity.
- Treating historical green/yellow as proof of current availability without freshness context.
