# Updates

Updates is Hotspotter's firmware-update surface. Shared connectivity, memory, OTA, and rollback contracts are defined in [Architecture](../ARCHITECTURE.md); release publication is documented in [Firmware releases](../operations/RELEASING.md). Future OTA hardening belongs in [Roadmap](../ROADMAP.md).

## Stable update check

**CHECK** requests foreground connectivity through the shared connectivity service, selects the best currently visible validated green network, downloads the Pages OTA catalog over certificate-validated HTTPS, and evaluates compatible published non-prerelease releases using semantic-version ordering.\n\nWhile Update is associating or connected, characterization yields new scan/association work so the selected network can hold the station radio. If no suitable validated network is currently available, passive scanning continues so a usable candidate can still be discovered.

The screen reports the current embedded version and update state. When a newer stable release is selected, **INSTALL** installs that exact stable candidate.

## Build browser

**BUILDS** exposes compatible entries retained in the current device catalog, including:

- current main candidate;
- open pull-request candidates;
- prepared draft releases;
- prereleases; and
- published releases.

The list identifies the source and version. Build detail shows source, version, label, and commit before explicit installation.

Candidate identifiers are not treated as semantic versions for the normal stable-update decision.

## Install and rollback path

Firmware acquisition streams the application image into the inactive ESP-IDF OTA slot. Before boot selection, the installer checks expected size, transfer SHA-256, embedded application metadata/project identity, and a SHA-256 readback of the flashed bytes.

After those checks pass and the inactive slot is committed as the next boot target, the Updates screen explicitly shows **UPDATE VALIDATED** with a flash-verification success message before reboot begins. The validated state remains visible briefly, followed by a short **REBOOTING** state, so a successful OTA does not appear to end with an incomplete write or unexpected reset.

The new image remains pending after reboot until mandatory Hotspotter startup initialization and UI initialization complete and the firmware confirms the image. ESP-IDF application rollback is enabled; reset/crash/power loss before confirmation causes rollback to the prior valid slot.

Leaving the Updates tab before commit cancels the active acquisition/install path and releases update connectivity ownership.

## Memory behavior

The downloaded catalog acquisition buffer grows in managed PSRAM. The update service currently also retains a bounded 32 KiB catalog working buffer and up to 32 materialized build records as static service state while parsing/browsing the catalog. The Pages publisher currently caps the serialized device OTA catalog at 8 KiB.

## Current limitations

- Hardware validation remains required for successful OTA, cancellation, interrupted transfer, verification failure, and rollback fault paths.
- The project baseline does not enable ESP32-S3 Secure Boot or signed-app enforcement. HTTPS plus catalog/image SHA-256 protects transport/image integrity relative to the published catalog, but the device does not independently authenticate firmware against an embedded signing key.
- Flash encryption is not enabled by the project baseline.
