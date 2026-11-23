# Contributing to Hotspotter

Changes should preserve the boundaries documented in the README, [Architecture](docs/ARCHITECTURE.md), [Characterization policy](docs/CHARACTERIZATION.md), [Serial control](docs/SERIAL_CONTROL.md), relevant [app pages](docs/apps/), and [Coding style](docs/CODING_STYLE.md).

Future/unimplemented work belongs in [ROADMAP.md](docs/ROADMAP.md).

## Architectural expectations

- Keep T-Deck physical facts behind the BSP.
- Domain code consumes semantic services rather than hardware handles.
- Keep Wi-Fi mechanism separate from Hotspotter connection/characterization policy.
- Keep credentials/profile secrets separate from characterization evidence/history.
- Keep JSONL/storage details beneath the characterization-history persistence adapter.
- Keep status derivation in the characterization domain, not UI widgets.
- Keep active network traffic bounded and explainable.
- Preserve current observation-session policy: no periodic green/yellow chatter after a successful characterization; automatic work starts at -80 dBm or stronger, failed attempts retry only after +4 dB RSSI improvement, and returning after session end permits a fresh first automatic attempt.
- Do not add network reconnaissance behavior as part of characterization, and keep packet capture receive-only.
- Keep secrets (passwords, the upload token, SD keys) in internal storage; nothing secret goes to the SD card.
- Every station use goes through the connectivity service; every SD access goes through the storage service's encrypted volume.
- UI controls work by touch, trackball and keyboard, following the shell's input contract.

## Toolchain and checks

Hotspotter uses clang-format 18 with deterministic full-tree formatting CI. Eligible non-draft PR/main runs also execute packaging tests and the ESP-IDF 6.1 ESP32-S3 candidate build; draft PRs skip the expensive firmware build.

## Change checklist

- The change belongs in the correct architectural layer.
- Public APIs make ownership, lifetime, units, ranges, and error semantics clear.
- Large/growable retained state uses PSRAM appropriately.
- Async work has a clear cancellation/quiescence lifetime.
- Credentials/secrets are neither committed nor logged.
- Active probe behavior remains bounded and benign.
- UI behavior does not silently redefine characterization policy.
- New or changed serial commands are listed in [Serial control](docs/SERIAL_CONTROL.md).
- Text files use LF line endings.
- Relevant documentation is updated.
- Planned behavior is not described as implemented.
- All applicable formatting/build CI checks pass.

## Documentation rule

Current-state documentation must describe implemented behavior only. Future/unimplemented behavior belongs in [ROADMAP.md](docs/ROADMAP.md).

If a code change modifies user-facing behavior, characterization eligibility/retry/session semantics, status derivation, persistence meaning, network traffic, uploaded data, memory/resource ownership, storage or encryption behavior, serial commands, or release operations, update the owning README/Architecture/Characterization/app/operations documentation in the same change.
