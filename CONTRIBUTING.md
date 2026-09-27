# Contributing to Hotspotter

Changes should preserve the boundaries documented in the README, [Architecture](docs/ARCHITECTURE.md), [Characterization policy](docs/CHARACTERIZATION.md), and [Coding style](docs/CODING_STYLE.md).

Future/unimplemented work belongs in [ROADMAP.md](docs/ROADMAP.md).

## Architectural expectations

- Keep T-Deck physical facts behind the BSP.
- Domain code consumes semantic services rather than hardware handles.
- Keep Wi-Fi mechanism separate from Hotspotter connection/characterization policy.
- Keep credentials/profile secrets separate from characterization evidence/history.
- Keep JSONL/storage details beneath the characterization-history persistence adapter.
- Keep status derivation in the characterization domain, not UI widgets.
- Keep active network traffic bounded and explainable.
- Preserve observation-session policy: no periodic green/yellow chatter while continuously visible; eligible unknown/red networks may retry conservatively; returning after departure permits a fresh characterization.
- Do not add network reconnaissance behavior as part of characterization.

## Toolchain and checks

Hotspotter uses clang-format 18 with deterministic full-tree formatting CI. The workflow also contains the ESP-IDF 6.1 ESP32-S3 build job; it activates once the firmware skeleton is present and skips draft pull requests, matching the RFScout/CaMo development pattern.

## Change checklist

- The change belongs in the correct architectural layer.
- Public APIs make ownership, lifetime, units, ranges, and error semantics clear.
- Large/growable retained state uses PSRAM appropriately.
- Async work has a clear cancellation/quiescence lifetime.
- Credentials/secrets are neither committed nor logged.
- Active probe behavior remains bounded and benign.
- UI behavior does not silently redefine characterization policy.
- Relevant documentation is updated.
- Planned behavior is not described as implemented.
- All applicable formatting/build CI checks pass.

## Documentation rule

Architecture changes are product changes. If a code change modifies characterization eligibility, retry policy, observation-session semantics, status derivation, persistence meaning, network traffic behavior, or service ownership, update the owning documentation in the same change.
