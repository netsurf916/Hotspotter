# Characterization policy

This document is the authoritative behavioral contract for the **implemented** characterization service: when Hotspotter actively interacts with an observed Wi-Fi network, how it interprets current evidence, and what semantic state it exposes to presentation code. Future policy and unfinished characterization work belong in [Roadmap](ROADMAP.md).

## Eligibility

An AP can be actively characterized only when:

1. its SSID is known; and
2. it is open, or Hotspotter has a matching user-supplied profile/credential for the SSID and security mode.

A secured network without credentials is passively observed only. An unresolved hidden SSID is not eligible.

Eligibility is re-evaluated whenever profiles change. When a profile is removed, matching secured APs leave the automatic queue, a pending manual request for one of them is discarded, and an attempt already in flight for one of them ends at its next poll without recording a result. Validated green/yellow state and SD history are not erased by profile removal.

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

## Scan / characterization scheduling

Hotspotter alternates passive observation and active characterization in bounded phases rather than allowing either activity to starve the other.

The passive scan dwell target is **200 ms per channel**. A 14-channel sweep therefore defines a **2.8-second nominal scheduling window**, even when the active regulatory channel set contains fewer channels.

After each completed passive scan, Hotspotter refreshes observations/RSSI and enters a characterization phase:

- the nominal characterization budget is **2.8 seconds**;
- automatic candidates are selected from the freshly observed eligible queue;
- the budget limits only when new automatic attempts may **start**; it never interrupts an attempt already in progress;
- if an attempt finishes before the nominal characterization budget expires, the next eligible candidate may begin immediately;
- once the nominal characterization budget has expired, no additional automatic attempt is started;
- an attempt already in progress when that budget expires is allowed to finish or reach its own workflow timeouts (see [Characterization sequence](#characterization-sequence)); and
- after that attempt completes, Hotspotter immediately returns to a full passive scan.

The characterization phase can therefore overrun its nominal 2.8-second budget by at most one attempt. This keeps the scan/characterization split roughly balanced and avoids mid-association or mid-probe preemption, while the per-attempt workflow timeouts bound how long passive scanning can be deferred.

## Characterization sequence

Each characterization attempt performs:

1. authenticate/associate through the shared Wi-Fi/connectivity services, pinned to the target BSSID and refusing any security mode weaker than the one observed for it (WPA/WPA2 and WPA2/WPA3 transition networks accept WPA2);
2. complete DHCP/network configuration; and
3. perform one certificate-validated HTTPS request to Cloudflare's `/cdn-cgi/trace` endpoint.

Each attempt, automatic or manual, is bounded by workflow timeouts rather than by the scheduling budget:

- **15 seconds** for association plus DHCP, measured from the start of the attempt (time spent while another connectivity client, a firmware update or an upload, holds the radio is not counted); reaching it ends the attempt as an association failure; and
- **10 seconds** for the HTTPS viability request once DHCP has completed.

Each finished attempt writes one diagnostic log line with the BSSID and its outcome (green, yellow with the HTTPS error/status, or the failure reason); SSIDs, credentials, and addresses are not logged.

The sequence is intentionally bounded. Hotspotter does not enumerate LAN hosts, scan subnets, probe arbitrary local devices, or walk unrelated services.

The Wi-Fi sniffer is off while the station associates and stays joined, so background packet capture pauses for the length of every attempt and resumes with the next passive scan (see [Architecture](ARCHITECTURE.md#packet-capture)).

## Status derivation

Green/yellow/red is domain state, not UI state.

- **Green** — association/DHCP succeeded and the verified Cloudflare HTTPS request returned HTTP 200.
- **Yellow** — association/DHCP succeeded but the verified HTTPS viability request did not pass, including the request failing to complete within its 10-second timeout.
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

Two controls submit an explicit characterization request:

- **Check** on a Nearby network page targets the network's current representative BSSID; and
- **Recheck this access point** on an access-point page targets that BSSID, and is offered only while it is currently observed and eligible.

Saving a password also requests a manual check of the network's representative BSSID. The `check` serial command requests one for the strongest currently observed BSSID of an SSID.

A manual request:

- bypasses the automatic -80 dBm floor and +4 dB retry gate;
- does not bypass network eligibility;
- does not preempt an already active characterization;
- is bounded by the same association/DHCP and HTTPS workflow timeouts as automatic attempts;
- is retained as the next manual request when another characterization is active, including when the same BSSID is already in flight; and
- runs before the next automatic background attempt.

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
- the gateway MAC address read from the station's ARP cache after a successful check, when present (optional `gateway_mac` in the journal's network object; kept across later records that lack it for the same gateway);
- the latest public egress IP reported by Cloudflare and Cloudflare serving-colo code when available; and
- aggregate location samples captured when a successful characterization completes, plus at most one backfilled sample for a durable BSSID that has no location yet (for example, one characterized before GPS had a fix), taken from the first later observation of that BSSID with a valid GPS fix.

A material SSID/security/network-configuration change resets validated status, validation time, success count, latest successful RSSI, and accumulated geographic state so stale usability or location evidence is not applied to materially changed network state. Public egress IP, Cloudflare colo, and gateway MAC are enrichment only: changes to any of them do **not** start a new network epoch.

Gateway/netmask and gateway MAC also serve as network-identity evidence. The `characterization_grouping` helper splits one SSID/security group into separate networks only when BSSIDs that both have a piece of evidence disagree on it; absent evidence never splits a group. See [Architecture](ARCHITECTURE.md#logical-network) for placement of BSSIDs without evidence.

Failed-attempt summaries, broad passive first/last-seen statistics, and observation-session diagnostics are not currently persisted in the history journal.

## Sightings

Every observation of an eligible AP with a known SSID is also offered to the sightings journal, whether or not the AP was ever characterized. The journal keeps the first observation of each BSSID and later ones only after the device moved 50 m with a fresh GPS fix. It exists for RFScoutWeb's map, is written separately from the characterization history, and has no effect on eligibility, scheduling, status, or rehydration. See [Architecture](ARCHITECTURE.md#sd-journals).

## Shared connectivity interaction

Characterization consumes the shared connectivity service rather than owning the Wi-Fi station directly.

The connectivity service arbitrates product consumers. An RFScoutWeb upload, then a firmware update, take priority over characterization without changing characterization truth. While either is actively connecting or connected, characterization yields new scan/association work; if it has no usable candidate, passive scanning continues so a future green candidate can still be discovered. Active characterization waits/resumes through the shared ownership path. The activity of a preempted attempt shows as **Paused** while an update holds the radio, and as **Joining** while an upload does.

Networks explicitly added by the user are exposed as such so connectivity selection can prefer them where otherwise suitable.

## Policy summary

> Scan broadly, characterize strong eligible networks quickly, retry failed automatic attempts only after meaningful +4 dB signal improvement, preserve validated success across transient failures, and bound characterization time so passive observation remains fresh.
