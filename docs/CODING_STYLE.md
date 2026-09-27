# Hotspotter coding style

Hotspotter borrows the established source/interface conventions from RFScout and the module-boundary discipline used by CaMo. Readability, explicit ownership, and deterministic formatting are preferred over compact code.

## C source

- Use C for firmware modules unless a dependency requires otherwise.
- Use Allman braces.
- Put spaces inside function-call parentheses and array subscripts: foo( value ), items[ index ].
- Prefix function arguments with a_.
- Prefer explicit comparisons for non-boolean values, including NULL == pointer, ESP_OK != result, and 0U == count.
- Keep one statement per line.
- Use descriptive names; standard protocol/hardware abbreviations are fine.
- Keep private helpers/state static.
- Use fixed-width integer types for protocol, hardware, persistence, geographic, and externally meaningful values.
- Use const wherever data is not modified.
- Keep timing, geometry, thresholds, and units explicit at interfaces.
- Do not use unbounded string operations.

The repository standardizes on **clang-format 18** with the canonical root .clang-format. `tools/check_format.py` is the authoritative checker for hand-maintained C/header files under `main/`; CI runs the full-tree audit.

Generated source such as `main/services/wireless/oui_database.inc` and `main/services/wireless/oui_database_extended.inc` is exempt from hand-formatting rules. The generator must produce deterministic, readable output and generated files should not be edited manually.

## Memory ownership and stack discipline

ESP32-S3 task stacks are constrained even when PSRAM is plentiful. Interface design must make ownership, lifetime, and copy behavior explicit.

- Prefer passing non-trivial structures by reference. Use `const T *` for borrowed read-only access and `T *` for borrowed mutable access.
- Passing or returning substantial structures by value is exceptional and requires a concrete reason.
- A pointer parameter is borrowed unless the interface explicitly documents ownership transfer or retention. A callee must not retain a borrowed pointer beyond its documented lifetime.
- Caller-owned status/output structures are appropriate for genuinely small snapshots. Structures containing arrays, strings, nested structures, retained model state, or expected future growth should normally be borrowed from their owning service instead of copied into every caller.
- Avoid defensive whole-structure copies merely to simplify lifetime reasoning.
- Whole-structure copies are appropriate when the copy itself establishes intentionally independent retained state, but that ownership decision must be obvious from the API and surrounding code.
- Across asynchronous boundaries, retain the smallest stable identity needed to re-resolve current state (for example BSSID or profile ID) rather than retaining a borrowed pointer or copying the complete model object.
- Service-owned model/snapshot APIs document how long borrowed pointers remain valid and what operation invalidates them.
- Keep automatic objects small in Wi-Fi callbacks, event handlers, tasks, and probe paths.
- Large scratch buffers and retained/growable observation or characterization state belong in PSRAM-backed managed memory.
- Prefer lightweight ordering/index structures over moving or sorting large records themselves.
- Internal RAM remains for task stacks, RTOS/driver state, DMA/peripheral-constrained buffers, and small latency-sensitive metadata.

## Headers and modules

- Every functional C module has a public .h and implementation .c.
- Public declarations belong in headers; implementation details remain in .c.
- Use static for file-local state/functions.
- Headers use #pragma once and include the types they need.
- Keep include groups readable: own header, project headers, SDK/external/standard headers.
- Public functions/types require concise Doxygen documentation.
- Public APIs document units, ranges, ownership, persistence/lifetime, and meaningful errors where not obvious.

## File headers

Hand-maintained .c and .h files should begin with:

~~~c
/**
    module.c : Short module description
    Description: Longer description when useful.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
~~~

The Description line is optional when the short description is complete.

## Layering rules

Expected responsibilities:

- bsp/ — T-Deck Plus physical facts and shared board-controller setup.
- services/ — reusable semantic hardware/transport capabilities.
- core/ — product-agnostic events/logging/scheduling/common primitives.
- app/ and ui/ — reusable lifecycle and presentation primitives where needed.
- product/domain — characterization, network/profile policy, persistence adapters, and Hotspotter UI.

Rules:

- Domain/application code does not configure peripherals directly.
- Services do not leak ESP-IDF bus/device handles upward.
- The Wi-Fi service owns Wi-Fi mechanism; Hotspotter domain policy owns when an AP may be joined.
- Credential/profile storage owns secrets; characterization owns references/evidence, not credentials.
- The persistence adapter owns JSONL/filesystem details; domain logic does not embed persistence-format logic.
- UI presents derived state and issues commands; it does not decide characterization truth.
- Avoid circular module dependencies.

## Events, errors, and asynchronous work

- Return errors to the layer that can interpret them.
- Do not silently convert required failures into success.
- Use events for semantic state transitions and logs for diagnostics; logs are not control flow.
- Synchronous event handlers remain lightweight.
- Queue storage/network work rather than blocking arbitrary producer stacks.
- Async operations have a clear cancellation/quiescence/lifetime model.
- Only one Wi-Fi characterization owns the station workflow at a time.
- Never log passwords, tokens, PSKs, TLS private material, or other secrets.

## Persistence

- Services own their persistent schemas and serialization; do not introduce a generic database/serialization layer without a demonstrated shared contract.
- Internal device configuration uses the atomic `persistent_store` abstraction on LittleFS.
- Durable characterization history uses the characterization-owned append-only JSONL journal on removable SD.
- Persistent formats carry explicit format/schema versions where replay or compatibility depends on structure.
- Do not write every passive scan/GPS observation to storage; persist the bounded semantic aggregates the product actually needs.
- Treat initial SD absence and write failures as recoverable where the owning service supports deferred work. Do not silently remount underneath consumers after mounted media is lost.
- Keep credentials/secrets out of SD history and logs.
- Geographic units and representation are explicit and consistent.

## UI/input expectations

- Touch is a primary interaction path.
- Keyboard support remains first-class where practical.
- Trackball up/down is a supported scrolling path. The center hold is reserved for the global input lock; do not assign conflicting center-button semantics without revisiting the shared input contract.
- UI consumes normalized/semantic input rather than raw GPIO/controller data.
- Status colors are domain-derived and are not recomputed independently by widgets.
- Textual badges are metadata, not substitutes for characterization state.

## Documentation maintenance

Documentation ownership is deliberate:

- `README.md` is the main current-product anchor and documentation map.
- `docs/ARCHITECTURE.md` owns implemented shared platform/service contracts and invariants.
- `docs/CHARACTERIZATION.md` owns implemented characterization-domain behavior and policy.
- `docs/apps/*.md` own implemented user-facing tab behavior, controls, data interpretation, and current limitations.
- `docs/ROADMAP.md` is the single authoritative location for future design, priorities, unfinished work, and open questions.
- `docs/GETTING_STARTED.md` owns contributor ramp-up, and this file owns source/style conventions.
- `docs/operations/RELEASING.md` is the operational release runbook.

Changes that alter user-visible behavior, characterization policy, supported hardware, persistence, memory ownership, resource lifecycle, storage behavior, or release operations must update the owning documentation in the same pull request.

Do not describe planned behavior as implemented in README, Architecture, Characterization, or an app page. Conversely, once behavior is implemented, move its lasting factual description out of roadmap design prose and into the appropriate current-state document; git history and pull requests remain the implementation history.
