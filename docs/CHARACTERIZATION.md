# Characterization policy

This document is the authoritative behavioral contract for the **implemented** characterization service: when Hotspotter actively interacts with an observed Wi-Fi network, how it interprets current evidence, and what semantic state it exposes to presentation code. Future policy and unfinished characterization work belong in [Roadmap](ROADMAP.md).

## Eligibility

An AP can be actively characterized only when:

1. its SSID is known; and
2. it is open, or Hotspotter has a matching user-supplied profile/credential for the SSID and security mode.

A secured network without saved credentials is passively observed only for automatic characterization. An unresolved hidden SSID is not eligible. A user may explicitly invoke **TRY SSID** for a currently observed supported personal WPA-family network; that narrow request may attempt the SSID itself as a transient passphrase even though the AP is not otherwise credential-backed.

## Observation sessions

Each BSSID is independently tracked as currently observed, temporarily missed inside the grace window, or departed/prior session ended.

The current session rules are:

1. first visibility starts a session;
2. a completed scan containing the BSSID keeps the session active and resets the missed-scan counter;
3. one or two consecutive completed scans may miss the BSSID without ending the session;
4. the third consecutive miss ends the session; and
5. queue membership still requires presence in the latest completed scan, so pending automatic work disappears immediately on a missed scan even while the observation session remains inside its grace window.

Reappearance after a session has ended starts a new observation session.

## Automatic characterization

Automatic characterization is intentionally aggressive enough to provide a rapid view of usable nearby networks while continuing to refresh passive observations.

An eligible BSSID may enter the automatic queue only when it is currently observed at **-80 dBm or stronger**. Automatic work remains BSSID-specific and single-flight.

For an eligible BSSID:

1. the first automatic attempt in an observation session becomes eligible once RSSI reaches at least -80 dBm;
2. if that attempt fails, Hotspotter records the RSSI at which the failed automatic attempt began;
3. the same BSSID becomes eligible for another automatic attempt in the same observation session only after its observed RSSI improves by at least **4 dB** from the most recent failed automatic-attempt RSSI;
4. each failed automatic retry establishes the new RSSI baseline for the next +4 dB gate; and
5. a successful green/yellow characterization ends automatic retries for that BSSID for the current session.

This RSSI-improvement gate is the retry/backoff mechanism. Hotspotter does not add a separate wall-clock retry delay for these same-session automatic retries.

Among queued automatic candidates, stronger currently observed RSSI is the primary scheduling signal so networks most likely to complete quickly are characterized first. Explicit/manual requests retain priority over the next automatic background request and are not blocked by the automatic -80 dBm/+4 dB gates.

A new observation session clears failed-attempt RSSI gating and permits the first >= -80 dBm automatic attempt again.

When a secured BSSID has multiple credentials available through its SSID/security profile, automatic characterization does **not** cycle through them. It prefers the credential ID previously known to work for that BSSID when available; otherwise it uses the profile's first credential. Alternate saved credentials are tested only through explicit user actions.

## Scan / characterization scheduling

Hotspotter alternates passive observation and active characterization in bounded phases rather than allowing either activity to starve the other.

The passive scan dwell target is **200 ms per channel**. A 14-channel sweep therefore defines a **2.8-second nominal scheduling window**, even when the active regulatory channel set contains fewer channels.

After each completed passive scan, Hotspotter refreshes observations/RSSI and enters a characterization phase:

- the nominal characterization budget is **2.8 seconds**;
- automatic candidates are selected from the freshly observed eligible queue;
- each individual automatic characterization attempt has a **2.8-second absolute maximum** for association, DHCP, and HTTPS viability;
- if an attempt finishes before the nominal characterization budget expires, the next eligible candidate may begin immediately;
- once the nominal characterization budget has expired, no additional automatic attempt is started;
- an attempt already in progress when that budget expires is allowed to finish or reach its own 2.8-second timeout; and
- after that attempt completes, Hotspotter immediately returns to a full passive scan.

The characterization phase can therefore overrun its nominal 2.8-second budget by less than one attempt. This deliberately avoids mid-association preemption while bounding how long passive scanning can be deferred.

## Characterization sequence

Each characterization attempt performs:

1. authenticate/associate through the shared Wi-Fi/connectivity services;
2. complete DHCP/network configuration; and
3. perform one certificate-validated HTTPS request to Cloudflare's `/cdn-cgi/trace` endpoint.

The sequence is intentionally bounded. Hotspotter does not enumerate LAN hosts, scan subnets, probe arbitrary local devices, or walk unrelated services.

## Status derivation

Green/yellow/red is domain state, not UI state.

- **Green** — association/DHCP succeeded and the verified Cloudflare HTTPS request returned HTTP 200.
- **Yellow** — association/DHCP succeeded but the verified HTTPS viability request did not pass.
- **Red / uncharacterized** — no usable successful characterization has been established for the AP.

Yellow records a meaningful intermediate connectivity result, but the current baseline does not classify the specific cause as captive portal, DNS restriction, TLS mismatch, or another restriction.

Security type and profile/user-added state remain independent metadata; they do not directly choose the color status.

## Continuously visible green/yellow APs

A green/yellow AP that remains in one continuous observation session is not periodically associated/probed merely because time passes.

Hotspotter continues passive observation and presentation while preserving the validated result. Wall-clock age alone does not reopen automatic characterization.

## Departure and reappearance

When an AP is absent long enough to end its observation session, its successful characterization remains available in memory and, when already durably recorded, in SD history.

If the same BSSID later reappears:

1. historical green/yellow state may be rehydrated when SSID/security still match the active configuration epoch;
2. a new observation session begins; and
3. the BSSID can again receive a first automatic attempt for the new session when it reaches the -80 dBm floor, regardless of retained historical green/yellow state; if that fresh attempt fails, same-session retries are gated by subsequent +4 dB RSSI improvements.

This leave/return transition is the current automatic freshness mechanism.

## Manual recharacterization

**RECHECK** on the BSSID detail screen submits an explicit characterization request for that currently observed eligible BSSID.

A manual request:

- bypasses the automatic -80 dBm floor and +4 dB retry gate;
- does not bypass network eligibility;
- does not preempt an already active characterization;
- is retained as the next manual request when another characterization is active; and
- runs before the next automatic background attempt.

The credential UI can also submit an explicit request with one exact saved credential. A successful association records that credential ID as the BSSID's known-good credential without changing the profile's other saved credentials.

**TRY SSID** is a separate explicit request for supported personal WPA-family modes. The SSID is held only as a transient candidate until association/DHCP succeeds. At that point the candidate is deduplicated/appended to the profile and its stable credential ID becomes the BSSID's known-good credential before normal HTTPS characterization continues. If association fails, persistent profile state is unchanged.

## Failed recharacterization

A failed association/connection attempt does **not** replace an already validated green/yellow result with red.

The current implementation preserves the last successful green/yellow characterization and ends the failed attempt. It does **not** yet retain a separate latest-attempt result/count for presentation or durable history.

## Persistence semantics

Persistent characterization is historical knowledge, not proof that a network is currently visible or usable.

A BSSID enters the append-only SD JSONL history only after producing green or yellow characterization. Passive-only/red observations are not durable history.

The current journal preserves:

- BSSID;
- SSID and security mode;
- validated green/yellow status;
- validation time;
- successful-characterization count;
- latest successful RSSI;
- network-configuration epoch data (netmask, gateway, and DNS material, with client-IP churn excluded from material-change decisions);
- the latest public egress IP reported by Cloudflare and Cloudflare serving-colo code when available; and
- aggregate location samples captured when a successful characterization completes, plus at most one backfilled sample for a durable BSSID that has no location yet (for example, one characterized before GPS had a fix), taken from the first later observation of that BSSID with a valid GPS fix; and
- the stable credential ID that authenticated successfully for the BSSID when applicable (never the password itself).

A material SSID/security/network-configuration change resets validated status, validation time, success count, latest successful RSSI, and accumulated geographic state so stale usability or location evidence is not applied to materially changed network state. Public egress IP and Cloudflare colo are enrichment only: changes to either do **not** start a new network epoch.

Failed-attempt summaries, broad passive first/last-seen statistics, and observation-session diagnostics are not currently persisted.

## Shared connectivity interaction

Characterization consumes the shared connectivity service rather than owning the Wi-Fi station directly.

The connectivity service arbitrates product consumers. Foreground Updates work can take priority over background characterization without changing characterization truth. While Update is actively connecting or connected, characterization yields new scan/association work; if Update has no usable candidate, passive scanning continues so a future green candidate can still be discovered. Active characterization waits/resumes through the shared ownership path.

Networks explicitly added by the user are exposed as such so connectivity selection can prefer them where otherwise suitable.

## Policy summary

> Scan broadly, characterize strong eligible networks quickly, retry failed automatic attempts only after meaningful +4 dB signal improvement, preserve validated success across transient failures, and bound characterization time so passive observation remains fresh.
