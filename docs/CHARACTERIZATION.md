# Characterization policy

This document is the authoritative behavioral contract for the characterization service: when Hotspotter actively interacts with an observed Wi-Fi network, how it interprets evidence, and what semantic state it exposes to presentation code.

## Goals

The policy should:

- find usable travel connectivity;
- remain benign and low-chatter;
- distinguish passive observation from active interaction;
- preserve useful historical knowledge;
- avoid declaring a known-good AP unusable from one transient failure;
- allow failed/uncharacterized eligible APs to eventually succeed;
- avoid periodic traffic when nothing meaningful has changed; and
- keep user-triggered recharacterization available.

## Eligibility

An AP/network can be actively characterized only if:

1. it is open; or
2. Hotspotter has an applicable profile/credential supplied by the user.

A visible secured network without credentials is passively observed only.

## Observation states

Each AP is independently tracked as not observed, observed in the current session, temporarily missed but inside the grace window, or departed/prior session ended.

The current baseline tolerates two consecutive missed completed scans and ends the observation session on the third miss. Queue membership still requires visibility in the latest completed scan, so stale automatic work expires immediately without treating a short scan gap as a departure. GPS movement may refine or accelerate departure later.

## First characterization

When an eligible AP is observed and no successful characterization exists, it is queued for automatic characterization. The queue is BSSID-specific and contains only currently visible APs.

### Red/uncharacterized retries

The executable baseline allows one automatic attempt per eligible BSSID per observation session. Conservative same-session retry/backoff and a global traffic budget remain planned.

A materially better RF condition, new credentials/profile material, or a new observation session may eventually reset or shorten that backoff policy.

## Successful characterization

### Green

Green means association/authentication succeeded, DHCP/network configuration succeeded, and required outbound viability probes succeeded.

### Yellow

In the current baseline, yellow means association/authentication and DHCP succeeded but the certificate-validated HTTPS viability request did not pass. A captive portal or another restriction may cause that outcome, but the baseline does not yet classify the specific cause.

Yellow is not unknown; it records a meaningful intermediate connectivity result.

## Continuously visible green/yellow APs

Once an AP has green/yellow characterization in the current observation session:

- do **not** periodically associate/probe merely because time passes;
- continue passive scanning/RSSI/GPS observation;
- continue presenting cached characterization;
- permit explicit user recharacterization at any time.

Wall-clock age alone does not make the engine active again.

## Departure and reappearance

If an AP is absent long enough to end its observation session, preserve its historical characterization.

If the same BSSID later reappears:

1. immediately rehydrate/display historical characterization;
2. begin a new observation session;
3. if still eligible, allow one fresh automatic characterization attempt;
4. update characterization only from completed evidence.

This is the preferred automatic freshness mechanism because leaving and returning represents a meaningful environmental transition.

## Manual recharacterization

Pressing **RECHECK** in an AP detail view sends an explicit request to the characterization service for a new characterization run.

The user action authorizes the normal characterization sequence for that AP. Future staged DNS/TCP, portal, TLS-identity, or time checks may extend that sequence without changing the user-facing authorization model.

Manual recharacterization bypasses the no-periodic-refresh rule but still respects single-flight/global concurrency and credential eligibility. It does not preempt an in-flight characterization; instead it is retained as the next characterization request ahead of automatic background work.

## Failed recharacterization

A failed recharacterization does **not** immediately replace green/yellow with red.

Possible transient causes include weak edge-of-range RF, association throttling, interference, AP load, temporary upstream failure, or captive infrastructure behavior.

Retain both:

- **last validated characterization**; and
- **latest attempt outcome**.

A future policy may eventually expire/demote old green/yellow after repeated failures across meaningful later sessions; that remains unresolved in the roadmap.

## Status and badges are separate

Color represents usability. Current independent textual metadata includes security type and profile/user-network state. Dedicated portal classification and a corresponding portal badge remain future work.

Security type never directly chooses green/yellow/red.

## Characterization stages

### Stage 1: join

Authenticate/associate, obtain DHCP configuration, and capture gateway/DNS/timing evidence.

### Stage 2: basic outbound viability

Perform one certificate-validated HTTPS request to the configured Hotspotter endpoint. HTTP 200 is enough for baseline green; a failed verified request after a successful join produces baseline yellow.

### Planned Stage 3: restriction characterization

When basic viability does not cleanly pass, gather only enough additional evidence to distinguish captive portal, DNS restriction, outbound restriction, TLS identity mismatch, or another supported yellow/failure reason.

### Planned Stage 4: identity/time

Where configured, validate expected TLS identity, use GPS UTC as an independent reference, compare/obtain NTP time, and record meaningful disagreement/failure.

Deep checks should not run merely to generate telemetry if basic evidence already answers the product question.

## Probe traffic policy

Do:

- DHCP/DNS required for connectivity;
- tiny configured HTTP(S)/TCP requests;
- NTP when useful;
- configured TLS identity checks.

Do not:

- enumerate LAN hosts;
- port scan;
- probe arbitrary devices;
- walk local subnets;
- repeatedly probe while stationary just to keep data fresh.

## Global scheduling

At minimum:

- passive scans continuously feed eligible, uncharacterized visible BSSIDs into the characterization queue;
- queued BSSIDs are removed when they are no longer present in the latest completed scan;
- only one characterization owns the Wi-Fi station workflow at a time;
- the baseline performs at most one automatic attempt per BSSID per observation session;
- future same-session retries must be rate-limited;
- dense environments must not cause an association storm;
- passive scanning gets opportunities between characterization jobs so stale queued BSSIDs can expire;
- retained manual requests run before the next automatic background attempt.

Exact budgets are tuning items.

## Persistence semantics

Persistent characterization is historical knowledge, not proof that the network is currently usable.

Durable SD history is intentionally selective. A BSSID enters the append-only JSONL history journal only after producing meaningful green or yellow characterization. Passive-only/red observations remain transient. The current journal preserves validated green/yellow status, validation time, successful-characterization count, latest successful RSSI, configuration epochs, and geographic samples captured when a meaningful characterization completes.

Persisting failed-attempt outcomes/counts, broader passive first/last-seen observation statistics, and observation-session diagnostics remains roadmap work. Those future additions must not erase the last validated green/yellow result.

## UI ordering

The primary list should make useful choices obvious:

1. currently observed green;
2. currently observed yellow;
3. historically useful green/yellow being refreshed or carrying a recent failed attempt;
4. red/uncharacterized eligible candidates;
5. passive-only networks as UI space permits.

Default sorting within useful groups is expected to favor RSSI. When screen space is constrained, green receives priority over yellow. Scrolling exposes less interesting rows.

## Policy summary

> Observe continuously, characterize eligible unknowns conservatively, preserve successful knowledge, do not chatter while the environment is unchanged, and try again when the device leaves and returns or the user explicitly asks.


## Interaction with shared connectivity

Characterization is a consumer of the shared connectivity service rather than the sole owner of the Wi-Fi station.

Background characterization work may yield radio ownership when another visible foreground consumer has a stronger request, such as the Updates screen performing an explicit update check. This scheduling decision does not alter characterization truth; it only delays or resumes active work.

Characterization exposes whether a network was explicitly added by the user so connectivity consumers can prefer those networks when selecting a path for non-characterization work.
