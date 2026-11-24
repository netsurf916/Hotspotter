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
- [x] Show a preempted attempt as **Paused** for every connectivity client.
- [x] RFScout Hotspots check pipeline: random locally administered station MAC per characterization join (factory MAC for uploads and updates), observational NTP query after DHCP, and an experimental gateway camera hint after a limited result, with reports on the card.
- [x] Bound the live AP table at 192 entries with RFScout's four-tier eviction.
- [x] Settings for automatic checks (**Auto check**) and the password-inference radius (**Match distance**); automatic checks wait for the history replay.
- [x] Keep the latest attempt outcome and Wi-Fi disconnect reason per BSSID in memory and show it on the access-point page.
- [ ] Turn the gateway camera hint from experimental into a reviewed feature, or drop it, once field reports have been looked at.

## Phase 3 - profiles and identity

- [x] Add connectivity arbitration service with client priority.
- [x] Prefer user-added networks when selecting an internet connection.
- [x] Add RFScout-style stable release checks.
- [x] Add explicit compatible build browsing/install for main, open PR candidates, drafts, prereleases, and releases.
- [x] Stream OTA firmware into the inactive slot with SHA-256/image/readback validation, commit, and reboot.
- [x] Confirm pending OTA images after mandatory startup checks so ESP-IDF rollback remains meaningful.
- [x] Cancel a firmware check, or an install still finding a network, when the **Firmware updates** page is left.
- [ ] Decide whether a download or verification in progress needs a cancel control.
- [ ] Move the update service's 32 KiB catalog working copy and materialized build table out of fixed internal RAM or otherwise reduce/justify the retained internal-RAM footprint; review cJSON allocation behavior at the same time.
- [x] Sign every firmware bundle in CI with the release key, name each build's signed metadata in the OTA catalog, and verify the signature on the device before an OTA install (unsigned builds are refused).
- [ ] OTA downgrade protection: refuse signed builds older than the running one, with an explicit override for development.
- [ ] Release-key rotation and revocation: a signed release that carries a new key, and a way to stop trusting a compromised one.
- [ ] Decide and document the pre-1.0 firmware-authenticity/storage threat model, including whether to enable Secure Boot/signed-app enforcement and flash encryption. Flash encryption would also protect the SD card keys, the upload token and saved passwords in LittleFS.
- [x] Hardware-validate a successful OTA: a T-Deck Plus installed v0.0.3 from the Pages catalog over Wi-Fi, restarted into it, confirmed the image and kept its SD card, passwords and settings.
- [ ] Hardware-validate OTA cancellation, interrupted transfer, verification failure, and rollback behavior.

- [x] Network profile service with stable profile IDs and service-owned JSON schema.
- [x] Credential storage in internal LittleFS.
- [x] Several profiles per SSID, each learning the BSSIDs it joined (32, oldest forgotten), with a minimum security rank; Known/Inferred/ambiguous/unmatched credential states from learned BSSIDs, nearby sightings and history location; schema 2 with migration from schema 1.
- [x] Join with profile (**Try**) and a Passwords page per network; Saved passwords list in System.
- [ ] Add stable profile references to SD-side network/history schema if the product needs that relationship beyond learned BSSIDs.
- [x] Credential entry UI for observed secured APs, masked with a show toggle.
- [x] Saved-password and Home markers in the Nearby list.
- [ ] Optional 802.1X enterprise (WPA2/WPA3-Enterprise) support, opt-in per network: it needs an identity, an EAP method and CA certificate validation in the profile, a UI to enter them, and `CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT` enabled again in `sdkconfig.defaults` (with its memory cost reviewed). Until then such networks read **Unsupported**.
- [ ] Make profile BSSID learning transactional like save/remove, so a LittleFS write failure cannot leave the learned list in RAM diverged from storage.
- [ ] TLS expectation model, preferably SPKI/public-key identity where appropriate.
- [x] GPS UTC bootstrap/reference through the shared time service.
- [x] Use SNTP when an upload needs a valid clock and has none.
- [x] Observational NTP during every check: recorded with its difference from trusted local time, adopted only by a clockless device.
- [ ] Define policy for acting on a network's NTP difference and for comparing network time with GPS time.

## Phase 4 - persistent history

- [x] SD-hosted append-only JSON Lines characterization journal with explicit format versioning.
- [x] Replace it with RFScout's Hotspots history format: segmented journal (256 KiB, 32 segments), characterization/location/summary records, persistent identities per (network identity, BSSID), background replay with progress, and a one-time migration of the single-file journal.
- [x] Replay durable JSONL history into a growable PSRAM-backed runtime index.
- [x] Characterization-owned persistence adapter keeping filesystem/journal details below domain logic.
- [x] Deferred ordered dirty-state flush: failed/unavailable history writes are queued in growable PSRAM and retried when the history journal becomes available.
- [x] Rehydrate matching historical green/yellow characterization for observed APs, including after late SD insertion.
- [x] Persist only meaningful green/yellow BSSID history; keep passive-only/red noise transient.
- [ ] AP/network relationship schema.
- [ ] Attempt summary schema, including durable failed-attempt outcome/counts without overwriting last validated green/yellow.
- [x] Separate identities when SSID/security or the network configuration (gateway, netmask, DNS, gateway MAC) conflicts, so status, counts and locations of a replaced network are not inherited; the client IP is no longer stored.
- [x] Location bounds per identity, with a location record for every located check and whenever the receiver moved 50 m, so RFScoutWeb can place every hotspot.
- [ ] Add accuracy-aware location aggregation if needed.
- [x] Encrypt the SD card (AES-256-CBC-ESSIV below FatFs, keys in internal flash, MAC-sealed header and backup), carrying a plaintext card's history across the conversion.
- [ ] SD loss/reinsert recovery: remount a reinserted card without a restart, and resume capture, journals and logs on it.
- [x] Journal compaction to one summary per identity, automatic after a replay of more than 1 MiB or at 32 segments, and manual from System → Checking & history.
- [ ] History aging: whether very old identities should ever be dropped.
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
- [x] Last attempt outcome and reason on the access-point page.
- [ ] Extend AP pages with durable recent-attempt context (attempts are kept in memory only).
- [ ] Show historical result while new-session characterization is pending.
- [ ] Recent-attempt failure indicator for a characterized network in the Nearby list that does not overwrite historical green/yellow (only uncharacterized rows show **Join failed**/**Timed out**).
- [x] Profile management list (System → Saved passwords).
- [x] Make profile save/remove transactional in memory so a persistent-store write failure cannot leave RAM diverged from LittleFS.
- [ ] Propagate/present persistence failures for UI-owned Nearby retention settings instead of silently keeping session-only changes when the LittleFS write fails.
- [ ] Decide whether automatic internal-LittleFS format-on-mount-failure is the desired long-term recovery policy. It now also deletes the SD card keys, the upload token and Homes, so the encrypted card is formatted on the next mount; if retained, provide clear user-visible data-loss/recovery semantics.
- [x] Hotspots view for durable yellow/green BSSID history with validation and aggregate location detail, loading progress, and **Set as Home** from history.
- [ ] Optional broader/coarse location-history visualization beyond the hotspot list.

## Phase 6 - field capture and sync

- [x] Background PCAPNG capture of management, data and control frames during passive scans, with Radiotap, the Kismet GPS option, size-capped segments, retention, pause while joined and at Home, and a dashboard.
- [x] Sightings journal of eligible APs with a 50 m movement gate.
- [x] Daily GPS breadcrumb track with speed-adaptive sampling.
- [x] RFScoutWeb upload: knock-and-approve enrollment with token fingerprint, schema 3 records from history, sightings, track and logs, captures confirmed by SHA-256, per-source cursors on the card, retries, source toggles and endpoint editing.
- [x] Upload the RFScout-format history and the gateway probe reports (Probes source with receipts); source choice v2 so new sources start on.
- [x] Home networks with presence detection, gateway verification, BSSID learning, battery floor, and one automatic upload per visit.
- [x] Retry an automatic Home upload that could not start; let a successful manual upload at Home count as the visit's sync.
- [ ] Poll the enrollment state on the device while approval is pending, so an approved device uploads without a second manual run.
- [ ] Retry an automatic Home upload within the same visit when it gave up or waited for approval.
- [ ] Rate-limit the retry of an automatic Home upload that cannot start (it is tried, and logged, every second).
- [ ] Upload-aware capture retention: prefer deleting segments that were already delivered.
- [x] Breadcrumb retention: delete the oldest daily track while the card has less than 256 MB free.
- [ ] Coordinate the free-space reserves: capture retention keeps only its segment size plus 64 MiB free, below the breadcrumbs' 256 MB, so a card filled by captures keeps little more than today's track.
- [ ] Settings to turn the track off or pause it at Home.
- [ ] Keep sightings that arrive while no card is mounted instead of dropping them.
- [ ] Capture modes beyond riding the scan, such as staying on one channel.
- [ ] Hardware-validate capture drop rates, encrypted SD throughput during capture and upload, and long-run card behavior.

## Phase 7 - LoRa scanner

- [x] Receive-only SX1262 driver on the shared SPI bus (TCXO, RF switch, sleep and wake).
- [x] Listen plans: each Meshtastic preset's default US slot, a LoRaWAN US915 sub-band 2 sweep, and a rotating survey.
- [x] Meshtastic header decoding; default-key decryption of NODEINFO, POSITION and TELEMETRY; text contents never kept.
- [x] LoRaWAN uplink and join-request headers.
- [x] Node list, node page, recent packets, noise floor, packets-per-minute chart and a 902-928 MHz band scan.
- [x] Journal of every packet with the observer's position in `/sdcard/lora`.
- [x] RFScoutWeb accepts `lora_packet` records and shows a LoRa map layer.
- [x] Upload the LoRa journal as `lora_packet` records (seq tag 6), with a LoRa source toggle.
- [ ] Validate reception on the air with real Meshtastic and LoRaWAN traffic (so far tested with injected packets and band scans only).
- [ ] Keep the node list across restarts.
- [ ] Custom Meshtastic channel names, keys and frequency slots; other regions' bands.

## Open policy questions

- How many failed recharacterizations across later sessions should eventually expire/demote an old green/yellow result?
- Should the baseline two-missed-scan grace window be tuned or made configurable?
- How should GPS distance and reported accuracy accelerate departure detection?
- After hardware testing, should the -80 dBm first-attempt floor or +4 dB failed-retry improvement gate be adjusted?
- After hardware testing, should the 200 ms/channel dwell or 2.8-second characterization window be adjusted, now that capture also depends on the dwell?
- How much attempt history should be retained versus aggregated?
- Should location bounds stay literal observation bounds, or also be expanded by reported accuracy?
- What aging rules, beyond compaction, should bound long-term history growth?
- Should Hotspotter supplement the Cloudflare HTTPS viability check with a plain-HTTP known-response probe for deterministic captive-portal detection?
- How should rotating infrastructure BSSIDs be grouped without over-merging unrelated networks?
- Should a card without this device's header be formatted only after confirmation, rather than at once?
- Should Hotspotter capture BLE advertisements alongside Wi-Fi frames, or stay Wi-Fi only?
- Should a manual upload be allowed over a yellow network or a Home that is not green?
- Should Hotspotter ever transmit on LoRa (for example as a Meshtastic node), or stay a passive listener?

## Recorded decisions

- **WEP and WPA (WPA1) stay supported.** RFScout's Hotspots does not join them; Hotspotter keeps joining them, ranked below WPA2. A WEP password is never tried on a WPA network or the reverse.
- **802.1X enterprise is deliberately not supported yet.** It needs an identity, an EAP method and CA validation per profile, and `CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT`, which the baseline disables (see [Architecture](ARCHITECTURE.md#memory-policy)). It is listed above as a future opt-in; until then enterprise and WAPI networks read **Unsupported**.
- **A lone saved password with no learned access points is inferred.** RFScout requires evidence; Hotspotter tries such a password so passwords saved before learning existed, or just typed in, keep working.
- **An NTP failure does not make a check yellow.** RFScout scores it; Hotspotter records the NTP evidence but derives status from the HTTPS check only.
- **The client IP address is not stored in history**, as in RFScout.

## Non-goals for the baseline

- LAN host discovery.
- Port scanning.
- Subnet enumeration.
- Automated probing of secured networks without user-supplied credentials.
- Transmitting during capture (deauthentication, probing, injection).
- Continuous periodic recharacterization of stable green/yellow APs.
- Treating SSID as a secure identity.
- Treating historical green/yellow as proof of current availability without freshness context.
