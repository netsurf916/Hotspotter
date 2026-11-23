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

All text files use UTF-8 and LF line endings, with a final newline and no trailing whitespace, as `.editorconfig` states. Do not commit CRLF files, including from Windows editors.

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
- LVGL objects, styles and other LVGL allocations come from PSRAM through the custom allocator in `ui/lvgl_port.c`; do not add a second LVGL heap or allocate widget state in internal RAM.
- Buffers handed from a driver callback to a task (such as capture frames) are preallocated pools; a callback never allocates or blocks.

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
- ui/ — the LVGL port, the shell, the theme and widget kit, presentation models (`ui_model`), and one `view_*.c` per dock view with its pages.
- product/domain — characterization, network/profile policy, and persistence adapters.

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
- Only one Wi-Fi characterization owns the station workflow at a time; every station use goes through the connectivity service.
- Serial-control handlers run on the main task like UI callbacks: they must not block, and they reply through `serial_control_reply()`.
- Never log passwords, tokens, PSKs, TLS private material, or other secrets.

## Persistence

- Services own their persistent schemas and serialization; do not introduce a generic database/serialization layer without a demonstrated shared contract.
- Internal device configuration uses the atomic `persistent_store` abstraction on LittleFS.
- Durable characterization history uses the characterization-owned segmented JSONL journal (RFScout's Hotspots history format) on removable SD.
- SD data goes through the storage service's mounted, encrypted volume. Do not mount the card another way or write its sectors directly; only the storage service and `sd_crypt` touch the card header and raw sectors.
- A service that writes an SD journal owns its directory, file naming, line format and retention; the upload service reads those files but never writes them.
- Persistent formats carry explicit format/schema versions where replay or compatibility depends on structure.
- Do not write every passive scan/GPS observation to storage; persist the bounded semantic aggregates the product actually needs.
- Treat initial SD absence and write failures as recoverable where the owning service supports deferred work. Do not silently remount underneath consumers after mounted media is lost.
- Keep credentials/secrets out of SD history and logs.
- Geographic units and representation are explicit and consistent.

## UI/input expectations

- Every control must work by touch, by trackball and by keyboard. Make each interactive widget focusable (LVGL buttons, switches, sliders and text areas are by default; rows and plain objects need `ui_focusable()`), so trackball up/down reaches it.
- Follow the shell's input contract (see [Architecture](ARCHITECTURE.md#ui-shell-and-input)): up/down move the focus, click and Enter activate, left/right switch views unless the focused widget takes them, a 0.8-2 s hold and Backspace (outside text fields) go back, keys `1`-`5` switch views, and the two-second center hold is reserved for the global input lock. Do not assign other meanings to these inputs without revisiting the shared contract.
- A widget that uses left/right itself (a stepper, a slider) sets `UI_FLAG_TAKES_LEFT_RIGHT`, or is a slider or text area; the shell then sends it the keys instead of switching views.
- Detail views are pages pushed with `ui_page_push()` and closed with `ui_page_pop()`; do not build modal overlays outside the page stack. A page that must close itself calls `ui_page_pop()`, which is deferred and safe from its own callbacks.
- Use the theme's colors, fonts and widgets (`ui_theme.h`) rather than screen-local styling. Set label text and colors through the `ui_label_set*` helpers, which skip unchanged values, so 4 Hz refreshes do not redraw needlessly.
- View refresh callbacks read service snapshots and update widgets; they do not block, write storage or start network work themselves.
- UI consumes normalized/semantic input rather than raw GPIO/controller data.
- Status colors are domain-derived and are not recomputed independently by widgets.
- Textual badges are metadata, not substitutes for characterization state.

## Documentation maintenance

Documentation ownership is deliberate:

- `README.md` is the main current-product anchor and documentation map.
- `docs/ARCHITECTURE.md` owns implemented shared platform/service contracts and invariants.
- `docs/CHARACTERIZATION.md` owns implemented characterization-domain behavior and policy.
- `docs/apps/*.md` own implemented user-facing view behavior, controls, data interpretation, and current limitations.
- `docs/SERIAL_CONTROL.md` owns the serial command set. A command added or changed in `serial_control_register()` calls updates its tables in the same change.
- `docs/ROADMAP.md` is the single authoritative location for future design, priorities, unfinished work, and open questions.
- `docs/GETTING_STARTED.md` owns contributor ramp-up, and this file owns source/style conventions.
- `docs/operations/RELEASING.md` is the operational release runbook.

Changes that alter user-visible behavior, characterization policy, supported hardware, persistence, memory ownership, resource lifecycle, storage behavior, or release operations must update the owning documentation in the same pull request.

Do not describe planned behavior as implemented in README, Architecture, Characterization, or an app page. Conversely, once behavior is implemented, move its lasting factual description out of roadmap design prose and into the appropriate current-state document; git history and pull requests remain the implementation history.
