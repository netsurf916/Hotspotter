# Firmware updates

**Firmware updates** is Hotspotter's firmware-update page, opened from [System](SYSTEM.md). Shared connectivity, memory, OTA, and rollback contracts are defined in [Architecture](../ARCHITECTURE.md); release publication is documented in [Firmware releases](../operations/RELEASING.md). Future OTA hardening belongs in [Roadmap](../ROADMAP.md).

## Page

<img src="../assets/screens/updates.png" width="320" align="right" alt="Firmware updates page: Not checked, Running and the version, then Check for update, Install update (disabled) and Browse builds" title="Firmware updates before a check">

The page shows the update state as a pill (**Not checked**, **Finding a network**, **Checking**, **Up to date**, **Update available**, **Checking signature**, **Downloading**, **Verifying**, **Verified - restarting**, **Restarting**, **Update failed**), a detail line (**Running** and the running version, the available version, download progress in KB with a bar, the error name, or **Uses the best verified network in range**), and three buttons: **Check for update**, **Install update** and **Browse builds**. The buttons are disabled while an operation runs; **Install update** is enabled only while the state is **Update available** and that release is signed.

## Stable update check

**Check for update** requests connectivity through the shared connectivity service, which selects the best currently visible validated green network, downloads the Pages OTA catalog over certificate-validated HTTPS, and evaluates compatible published non-prerelease releases using semantic-version ordering.

While the update holds the radio, characterization yields new scan/association work and packet capture pauses. An upload has priority over an update. If no suitable validated network is currently available, passive scanning continues so a usable candidate can still be discovered.

When a newer stable release is selected, the System view shows its version beside **Firmware updates**, and **Install update** installs that exact stable candidate.

## Build browser

**Browse builds** opens the list of compatible entries retained in the device catalog, fetching the catalog first when it has not been fetched yet:

- current main candidate;
- open pull-request candidates;
- prepared draft releases;
- prereleases; and
- published releases.

Each row shows the version and its source (**main**, **PR #N**, **draft**, **prerelease** or **release**). Selecting one shows source, version, label, and commit, with **Install this build**.

Candidate identifiers are not treated as semantic versions for the normal stable-update decision.

## Signed builds

<img src="../assets/screens/build-signed.png" width="320" align="right" alt="Build page for a main candidate: Source main, Version, Commit, Signature: Signed build in green, and Install this build" title="A signed build, ready to install">

Only builds signed in CI with the Hotspotter release key can be installed. A build's page shows **Signature: Signed build**, or **Not signed: cannot install** for builds packaged before signing (v0.0.3 and earlier) or listed without their signature, and **Install this build** is disabled for those. An unsigned stable release shows as **Update available** with **is not signed and cannot be installed**, and **Install update** stays disabled. Installing shows **Checking signature** while the device fetches the build's signed `ota-image.json` and verifies it, and only then **Downloading** the image. **Signature check failed** means the signature is missing, malformed or not the release key's; **Signed data does not match** means the signature is good but describes a different build than the catalog offered. Either way no image is downloaded, the update partition is not touched (so the previous image there stays intact) and the boot partition is not changed. The serial command `release-key` prints the fingerprint of the key the firmware trusts. See [Signatures](../operations/RELEASING.md#signatures).

## Install and rollback path

Firmware acquisition streams the application image into the inactive ESP-IDF OTA slot. Before boot selection, the installer checks expected size, transfer SHA-256, embedded application metadata/project identity, and a SHA-256 readback of the flashed bytes.

After those checks pass and the inactive slot is committed as the next boot target, the page shows **Verified - restarting** briefly, then **Restarting**, so a successful OTA does not appear to end with an incomplete write or unexpected reset.

The new image remains pending after reboot until mandatory Hotspotter startup initialization, the LVGL port and the UI shell complete and the firmware confirms the image. ESP-IDF application rollback is enabled; reset/crash/power loss before confirmation causes rollback to the prior valid slot.

Leaving the page (Back, or switching views) cancels an operation that is still **Finding a network** or **Checking** the catalog, including an install that has not found a network yet, and releases the radio. A download or verification already under way continues in the background, and its state is shown again when the page reopens.

## Memory behavior

The downloaded catalog acquisition buffer grows in managed PSRAM. The update service currently also retains a bounded 32 KiB catalog working buffer and up to 32 materialized build records as static service state while parsing/browsing the catalog. The Pages publisher currently caps the serialized device OTA catalog at 8 KiB.

## Current limitations

- There is no cancel control; an install that is downloading or verifying can only be interrupted by a reset, which leaves the current slot bootable.
- A successful OTA has been validated on a T-Deck Plus (installing v0.0.3). Cancellation, interrupted transfer, verification failure and rollback have not been tested on hardware yet.
- The project baseline does not enable ESP32-S3 Secure Boot or signed-app enforcement. OTA installs are authenticated against the embedded release key, but anyone with USB access can still flash any image.
- There is no downgrade protection: any signed build in the catalog can be installed, including an older one.
- Flash encryption is not enabled by the project baseline.
