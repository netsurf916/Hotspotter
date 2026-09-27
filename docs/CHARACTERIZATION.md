# Characterization policy

This document is the authoritative behavioral contract for the **implemented** characterization service: when Hotspotter actively interacts with an observed Wi-Fi network, how it interprets current evidence, and what semantic state it exposes to presentation code. Future policy and unfinished characterization work belong in [Roadmap](ROADMAP.md).

## Eligibility

An AP can be actively characterized only when:

1. its SSID is known; and
2. it is open, or Hotspotter has a matching user-supplied profile/credential for the SSID and security mode.

A secured network without credentials is passively observed only. An unresolved hidden SSID is not eligible.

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

When an eligible BSSID is observed and has not yet received its automatic attempt for the current session, it may be queued for characterization.

The current scheduler:

- keeps work BSSID-specific;
- requires the BSSID to be currently visible;
- allows at most one automatic attempt per eligible BSSID per observation session;
- prefers user-added networks among queued candidates and then stronger RSSI;
- runs only one characterization station workflow at a time; and
- gives retained manual requests priority over the next automatic background request.

A new observation session clears the per-session attempt gate.

## Characterization sequence

The current executable sequence is:

1. authenticate/associate through the shared Wi-Fi/connectivity services;
2. complete DHCP/network configuration; and
3. perform one certificate-validated HTTPS request to the configured Hotspotter endpoint.

The sequence is intentionally bounded. Hotspotter does not enumerate LAN hosts, scan subnets, probe arbitrary local devices, or walk unrelated services.

## Status derivation

Green/yellow/red is domain state, not UI state.

- **Green** — association/DHCP succeeded and the verified HTTPS request returned HTTP 200.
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
3. the BSSID becomes eligible for one new automatic characterization attempt if current policy still permits it.

This leave/return transition is the current automatic freshness mechanism.

## Manual recharacterization

**RECHECK** on the AP detail screen submits an explicit characterization request for a currently observed eligible BSSID.

A manual request:

- bypasses the one-automatic-attempt-per-session gate;
- does not bypass eligibility;
- does not preempt an already active characterization;
- is retained as the next manual request when another characterization is active; and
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
- network-configuration epoch data (netmask, gateway, and DNS material, with client-IP churn excluded from material-change decisions); and
- aggregate location samples captured when a successful characterization completes.

A material SSID/security/network-configuration change resets validated status, validation time, success count, and latest successful RSSI so stale usability evidence is not applied to materially changed network state. The current history row does not yet reset its accumulated geographic sums/count for that epoch change; this limitation is tracked in the roadmap.

Failed-attempt summaries, broad passive first/last-seen statistics, and observation-session diagnostics are not currently persisted.

## Shared connectivity interaction

Characterization consumes the shared connectivity service rather than owning the Wi-Fi station directly.

The connectivity service arbitrates product consumers. Foreground Updates work can take priority over background characterization without changing characterization truth; active characterization waits/resumes through the shared ownership path.

Networks explicitly added by the user are exposed as such so connectivity selection can prefer them where otherwise suitable.

## Policy summary

> Observe continuously, characterize only eligible named networks, allow one automatic attempt per BSSID/session, preserve validated success across transient failures, avoid periodic chatter while continuously visible, and try again after departure/reappearance or explicit user request.
