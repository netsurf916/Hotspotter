# Firmware releases

Hotspotter separates continuous validation from durable firmware releases. Pull requests and pushes to `main` can build short-lived candidate artifacts, but they do not create tags or GitHub Releases. A release begins only when a maintainer deliberately runs the **Prepare firmware release** workflow.

## Bundle contents

The release packager validates ESP-IDF build metadata before producing files. Hotspotter currently requires:

| Image | Flash offset | Purpose |
| --- | ---: | --- |
| Bootloader | `0x0` | ESP32-S3 second-stage bootloader |
| Partition table | `0x8000` | Hotspotter 16 MB A/B flash layout |
| OTA metadata | `0xD000` | ESP-IDF OTA slot-selection/rollback metadata |
| Application | `0x10000` | Initial Hotspotter application in the first OTA slot |

The bundle contains a combined image for ordinary installation, the application/bootloader/partition-table component images for development and recovery, SHA-256 checksums, installation instructions, structured build metadata, an immutable `ota-image.json` metadata fragment, and an ESP Web Tools manifest. The combined image also contains the generated ESP-IDF OTA metadata image required to initialize the A/B boot state. It does not contain the ESP-IDF build tree. The ESP32-S3 firmware validates the supported T-Deck profile at runtime.

`ota-image.json` describes the application image for both release and candidate bundles: normalized embedded version, packaged build commit, project ID, stable hardware target ID, ESP-IDF target, partition-layout generation, size, and SHA-256. Release packaging rejects a build when ESP-IDF's generated `project_description.json` does not report the same embedded project version being packaged. Compatibility policy is intentionally not encoded as a pre-1.0 version-range or waypoint field; compatibility is bounded by the currently published build set plus hard identity/layout/image checks on the device.

At startup, Hotspotter logs the running firmware version, OTA partition label, exact stored application-image byte length, and SHA-256 before mandatory platform/UI initialization and OTA confirmation. The digest covers the same application-image bytes used by the packaged `*-app.bin`, so it can be compared directly with `ota-image.json` / `SHA256SUMS`. This provides an explicit boot identity marker when validating OTA success versus crash/reset/rollback behavior.

`manifest.web.json` is consumed by the browser flasher. The Pages deployment mirrors the manifest and referenced combined image onto the same HTTPS origin so flashing does not depend on cross-origin access to GitHub release or Actions URLs.

## Signatures

Every bundle is signed, release and candidate alike, so a file's origin in this repository's GitHub Actions can be checked. After packaging, `tools/sign_release.py sign` signs `SHA256SUMS` and `ota-image.json` with the ECDSA P-256 release key and writes `SHA256SUMS.sig` and `ota-image.json.sig` (DER ECDSA-SHA256) beside them and into the bundle zip. `SHA256SUMS` lists every other file in the bundle, so its signature covers all of them; `ota-image.json.sig` covers the application's SHA-256, size, version and commit on its own, for a device that fetches only the OTA metadata.

The private key exists only in the `HOTSPOTTER_RELEASE_SIGN_KEY` repository secret, which only the signing step reads; the build itself never sees it. The public half is committed as `tools/release-signing-public-key.pem` (fingerprint `cee3c2573eb253cf6f0827e6c50a6fe333446cf0e85dfaa558bd4c18483e9d52`, the SHA-256 of its DER encoding). It is the same key RFScout uses. Signing refuses a secret whose public half differs from that file, and a build without the secret fails rather than producing an unsigned bundle. The draft-release job verifies the downloaded bundle again before it creates the tag.

Candidates are signed with the same key as releases. That makes a candidate as authentic as a release, not as endorsed: what separates them is the version (`candidate-<sha>`), the catalog entry, and the `main` branch every signed commit had to reach.

The device checks `ota-image.json.sig` before an OTA install and refuses unsigned builds (v0.0.3 and earlier are unsigned); see [Firmware release and OTA architecture](../ARCHITECTURE.md#firmware-release-and-ota-architecture). The firmware build embeds the committed public key (`tools/generate_release_key.py`), and `release-key` on the serial console prints the fingerprint it trusts, which must be the one above. Changing `tools/release-signing-public-key.pem` therefore changes which builds a device will accept: a device only accepts builds signed by the key it was built with, so a new key needs a release signed by the old key that carries the new one.

To check a downloaded bundle, run `python tools/sign_release.py verify --dist <directory>`, or with OpenSSL alone:

```sh
openssl dgst -sha256 -verify tools/release-signing-public-key.pem -signature SHA256SUMS.sig SHA256SUMS
sha256sum -c SHA256SUMS
```

## Candidate artifacts

The normal **Build and formatting** workflow:

1. runs the complete clang-format 18 audit and release-packager tests;
2. builds Hotspotter with ESP-IDF 6.1 for eligible non-draft PR/main runs, embedding the deterministic `candidate-<sha>` version into application metadata;
3. creates a combined raw image with `idf.py merge-bin`;
4. validates/packages the flash layout;
5. [signs](#signatures) the bundle; and
6. retains the candidate bundle as a short-lived GitHub Actions artifact.

New draft pull requests intentionally skip the expensive ESP-IDF candidate build. Mark a PR Ready for Review when a fresh browser-flashable candidate is needed. If a PR already has a successful candidate for its current head and is later converted back to draft without changing that head, the existing candidate remains eligible for the browser flasher until the PR changes, closes, or the artifact expires.

Candidate artifacts are diagnostic build products, not releases, and are never marked stable automatically. Pull-request candidates identify both the PR head used to discover the workflow run and the packaged merge-ref commit that produced the tested firmware bytes; OTA integrity metadata is tied to the packaged commit.

## GitHub Pages publication

The **Publish Hotspotter Pages** workflow produces one static deployment containing the browser flasher plus the unified in-device OTA build catalog. GitHub Releases and short-lived candidate artifacts are the source build inventory; Pages is a generated deployment view.

### Browser flasher

The browser flasher is intentionally a continuous view of Hotspotter's current development and release lifecycle. A stable catalog can contain all of the following at the same time:

- the newest successful candidate for the current `main` HEAD;
- successful candidates for current open pull requests;
- prepared GitHub draft releases;
- prerelease releases; and
- published releases.

The **Publish Hotspotter Pages** workflow reevaluates the catalog when a **Build and formatting** workflow completes, when a pull request closes, when a release is published, when supported release deletion events are delivered, and when started manually. Successful **Prepare firmware release** completion also dispatches a flasher refresh so a newly prepared draft can become available for hardware validation without waiting for an unrelated CI event.

Release events are relay-only. GitHub executes a `release`-triggered workflow in the release tag context, while the `github-pages` environment is intentionally restricted to `main`. The release-triggered job therefore dispatches **Publish Hotspotter Pages** on `main`; only that main-context run assembles and deploys Pages. Do not move Pages deployment back into the tag-context release run or weaken the environment restriction to make it pass.

Each completed Pages deployment is rebuilt from the current repository state rather than incrementally editing the previous deployment. Current `main`, current PR heads, and currently visible GitHub Releases are rediscovered each time. This means expired candidate artifacts, closed PR candidates, and withdrawn releases disappear from the next successful reconciliation rather than remaining as permanent Pages content.

Candidate publication is intentionally atomic around the current repository snapshot. Before replacing the deployed Pages site, the workflow requires the current `main` HEAD to have a completed Build and formatting run; otherwise the refresh is deferred and the previously deployed flasher remains untouched. Open PR candidates are opportunistic: only current PR heads with a live successful candidate artifact are included, while PRs with missing, pending, failed, skipped, or expired candidate builds are omitted from that refresh.

The workflow captures the exact `main` and open-PR head/draft snapshot and revalidates it immediately before Pages deployment. If `main`, any PR head, draft state, or open/closed membership changes while the site is being assembled, publication is deferred rather than deploying a mixed repository snapshot.

Candidate discovery searches successful workflow runs for the requested source head until it finds a live `hotspotter-candidate-*` artifact instead of assuming the newest successful run necessarily contains firmware. Pull-request lookup additionally filters runs by PR number so two PRs sharing a head SHA cannot cross-select each other's merge-ref firmware.

The current successful `main` candidate is exposed as a development entry. Normally it comes from the automatic push build; an explicitly dispatched **Build and formatting** run for the exact current `main` HEAD is also valid. This provides a recovery path when an automation-generated commit cannot trigger a second workflow through GitHub's `GITHUB_TOKEN` recursion protection. Open PR candidates are exposed independently. Candidate entries are presented ahead of ordinary release history for development/testing convenience.

If a named draft, prerelease, or published release represents the same packaged commit as the current `main` candidate, the named release supersedes that duplicate `main` entry. This preserves a single meaningful identity for identical firmware while leaving unrelated PR candidates visible.

Release entries are included only when the required browser-flasher assets are present. Draft releases are not subject to the published-release history limit; published release history is capped independently so a newly prepared draft cannot be pushed out of the catalog by older releases.

Each deployment is self-contained: firmware files and manifests are copied into the Pages artifact rather than fetched by the browser from authenticated Actions endpoints.

**Important:** GitHub draft status is not a privacy boundary for Hotspotter firmware once a draft has been successfully prepared. The release-preparation workflow triggers a browser-flasher refresh, and valid draft release assets are mirrored into the public GitHub Pages site so they can be installed for pre-publication hardware validation. Anyone who knows or discovers the Pages site can download those mirrored files before the GitHub Release is formally published. Do not place confidential, embargoed, security-sensitive, or otherwise non-public firmware/assets into a prepared draft. Use a separate private validation path if the firmware must remain private until publication.

GitHub does not emit `release: deleted` workflow activity for draft releases. As a result, manually deleting a prepared draft cannot trigger an immediate event-driven cleanup. A maintainer must run **Publish Hotspotter Pages** manually after deleting a draft so the withdrawn release is removed from the public Pages mirror. Treat a deleted draft as potentially still downloadable from the previous Pages deployment until that reconciliation succeeds.

Publishing a draft triggers an immediate release event. That tag-context event relays a fresh flasher run onto `main`, and the main-context run removes the draft label once candidate state is stable. Deleting a published/non-draft release can use the same relay where GitHub supplies that event.

The static flasher shell uses the repository's `assets/logo.png` branding and Hotspotter orange/white visual theme. GitHub Pages uses **GitHub Actions** as its publishing source. The flasher requires HTTPS and Web Serial; Chromium-based desktop browsers such as Edge and Chrome are the supported path.

The candidate portion of a Pages deployment represents current testable development builds rather than permanent hosting for historical CI artifacts. Published GitHub Releases provide the durable firmware history.



### In-device OTA catalog

The same Pages deployment builds `ota/catalog.json` from the same normalized build inventory shown by the browser flasher. Mirrored builds carrying valid `ota-image.json` metadata are eligible for device-catalog retention:

- the current successful `main` candidate;
- successful candidates for open pull requests;
- prepared draft releases;
- prerelease releases; and
- published releases.

The default **Check for update** path considers only published, non-prerelease releases and applies ordinary semantic-version ordering. Explicit/manual build selection is different: it selects the exact main/PR/release build requested by the user and does not pretend candidate identifiers participate in SemVer ordering.

Before a build is emitted into the OTA catalog, the Pages builder verifies that its OTA metadata agrees with the browser-catalog version/commit and that project, hardware target, ESP-IDF target, partition-layout generation, application size, and SHA-256 are exactly what Hotspotter expects. Device-facing labels are generated as bounded ASCII rather than copying arbitrary release titles. Pages caps the serialized OTA catalog at 8 KiB, retaining the newest official stable releases first and then the newest remaining builds. On-device acquisition grows the incoming catalog buffer in managed PSRAM; the update service then parses it through its bounded working storage. The application image itself remains under the same `firmware/...` Pages path used by the mirrored build; the OTA catalog points to that exact artifact rather than maintaining a second copy.

Each catalog build also names its signed metadata, so the device never has to guess file names:

```json
"metadata": {
  "path": "firmware/releases/v0.0.4/ota-image.json",
  "signature": "firmware/releases/v0.0.4/ota-image.json.sig"
}
```

`path` is always present. `signature` is present only when the mirrored build carries [`ota-image.json.sig`](#signatures); builds packaged before CI signing (v0.0.3 and earlier) list no signature, are unsigned, and the device will not install them. The device fetches both files from beside the artifact and treats a build whose `metadata` names any other location as unsigned. The catalog itself is not signed: it is only an index, and the device trusts a build's identity, size and SHA-256 from the signed `ota-image.json` alone, requiring them to match the catalog entry. Pages checks only that a signature file has a plausible DER size; it does not verify it.

Legacy browser-flasher releases that predate `ota-image.json` may be skipped temporarily during the transition. Once the first OTA-capable release is published, the intended pre-1.0 policy is to remove incompatible legacy releases rather than preserve upgrade shims for them.

## Preparing a draft release

From the repository **Actions** page, select **Prepare firmware release**, choose **Run workflow**, and provide:

- a release version in `vX.Y.Z` form, for example `v0.0.1`;
- a source ref, normally `main`; and
- whether the release should be marked prerelease.

The workflow resolves the source ref to an immutable commit and rejects requests when the version is malformed/duplicate, the source is not part of `main`, or the source contains no commits after the latest published release.

It repeats formatting, packaging tests, the ESP-IDF 6.1 build, and bundle generation at that exact commit. The build embeds the requested semantic version without the leading `v` into ESP-IDF application metadata, and the packager verifies that embedded version before producing release assets. Only after those jobs pass does it create the semantic version tag at the validated commit and then create the **draft** GitHub Release against that existing tag. This explicit ordering prevents GitHub from assigning a temporary `untagged-*` release identity while a release is under review.

If draft creation itself fails after the workflow has pushed the tag, the workflow removes that newly-created tag before exiting. A successfully prepared draft intentionally retains its semantic tag while release notes and hardware validation are completed. The workflow never publishes the GitHub Release automatically.

A successfully prepared draft is nevertheless **publicly exposed through the browser flasher**: its valid web-flasher assets are mirrored to GitHub Pages as a draft-labeled catalog entry. Treat draft preparation as the point at which the firmware becomes publicly downloadable for validation purposes, not as a private staging step.

## Publishing

Before publishing a draft:

1. confirm that the firmware and release assets are suitable for public exposure;
2. review the generated release notes/version;
3. verify the archive/checksums;
4. perform applicable hardware installation and smoke tests on the supported T-Deck profile;
5. record hardware validation in the release notes; and
6. publish the release deliberately through GitHub.

Publishing preserves the semantic tag created during draft preparation. The release publication event automatically starts the tag-context relay, which dispatches **Publish Hotspotter Pages** on `main`. The main-context run discovers the now-published release state and republishes the firmware catalog so the draft label is removed once candidate state is stable. The flasher does not rebuild firmware during publication/deployment.

## Withdrawing a prepared draft

If a prepared draft should no longer be available, delete the GitHub draft release and then run **Publish Hotspotter Pages** manually to reconcile the published catalog.

Because GitHub does not generate draft-release deletion workflow events, deleting the GitHub draft alone does not remove files from an already deployed Pages snapshot.

## Compatibility before v1.0.0

Hotspotter versions before `v1.0.0` are development releases and do not promise backward compatibility. The active GitHub Release/Pages inventory is the supported install universe rather than a permanent historical upgrade graph.

When a pre-1.0 change intentionally breaks the OTA partition/update contract, old incompatible releases should be removed from the active GitHub Release set and Pages should be republished. Devices crossing that boundary use the combined clean-install/recovery image. Hotspotter does not carry migration waypoints or version-range shims solely to preserve superseded pre-1.0 firmware.

This policy does **not** remove installation sanity checks. Every device-side install still has to match Hotspotter project identity, supported hardware target, ESP32-S3 target, current partition-layout generation, image size, embedded image metadata, transfer SHA-256, and post-write flash-readback SHA-256 before the image can become bootable.

## Installation behavior

The combined image is a clean installation/recovery image flashed at `0x0`. It contains the bootloader, A/B partition table, initialized OTA metadata, and application. Flashing it rewrites the internal-flash regions covered by that combined image, including NVS/OTA metadata, but does not itself include or erase the separate LittleFS storage partition. A partition-layout change can still make prior internal state incompatible. Removable SD contents are not part of the image and are not erased by flashing internal storage. The SD card is encrypted with keys kept in LittleFS, so anything that erases LittleFS (a full flash erase, or a partition-layout change that moves it) makes the card unreadable, and the device formats it on the next boot.

The current firmware baseline includes the A/B partition and rollback foundation. Any pre-1.0 release that predates or intentionally breaks the active A/B/OTA contract is outside the supported install universe when incompatible with the current layout; devices crossing such a boundary use the combined clean-install/recovery image.

Separate component images remain development/recovery artifacts. The in-device installer, explicit build-selection UI, and first-boot rollback-confirmation path are implemented; remaining OTA fault-injection and hardware-validation work is maintained in [ROADMAP.md](../ROADMAP.md#phase-3---profiles-and-identity).

## Reproducibility

Hotspotter enables ESP-IDF reproducible-build configuration and generates deterministic package metadata/checksums/ZIP output. Reproducing a firmware build still requires the same source revision, ESP-IDF/toolchain, generated source inputs, and managed-component resolution.

`dependencies.lock` is generated and ignored rather than treated as a source artifact. Reproducing a historical firmware build therefore also requires resolving the same managed-component versions from the declared manifests and ESP-IDF/component-registry inputs.
