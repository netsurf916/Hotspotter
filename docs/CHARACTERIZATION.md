# Characterization policy

This document is the authoritative behavioral contract for the **implemented** characterization service: when Hotspotter actively interacts with an observed Wi-Fi network, how it interprets current evidence, and what semantic state it exposes to presentation code. Future policy and unfinished characterization work belong in [Roadmap](ROADMAP.md).

## Eligibility

An AP can be actively characterized only when:

1. its SSID is known; and
2. it is open (or OWE), or a saved password can be chosen for it (see [Saved passwords](#saved-passwords)).

A secured network without a usable password is passively observed only. An unresolved hidden SSID is not eligible. 802.1X enterprise, WAPI and unknown security modes are never eligible (**Unsupported**). WEP and WPA (WPA1) networks are eligible like WPA2 and WPA3 ones.

Eligibility is re-evaluated whenever profiles or the checking settings change. When an AP loses its password (the profile was forgotten, or its evidence no longer singles one out), it leaves the automatic queue, a pending manual request for it is discarded, and an attempt already in flight for it ends at its next poll without recording a result. Validated green/yellow state and SD history are not erased by profile removal.

## Saved passwords

Several saved passwords (profiles) may share an SSID. Each profile records the security it was first saved for and accepts that security or stronger, ranked WEP < WPA < WPA2 < WPA3; a mixed mode ranks as its weakest member (WPA/WPA2 as WPA, WPA2/WPA3 as WPA2). A WEP profile serves WEP networks only, and no other profile serves a WEP network. A profile is **compatible** with an AP whose SSID matches and whose security it accepts.

Each AP gets one credential state:

- **No password** — open or OWE;
- **Known** — a compatible profile has joined this exact BSSID before (it is one of the profile's learned BSSIDs);
- **Inferred** — exactly one compatible profile has evidence here. A profile has evidence when one of its learned BSSIDs was heard within the last 8 seconds, or when the current GPS fix lies within **Match distance** of the location bounds recorded in history for one of its learned BSSIDs. A profile that has learned no BSSID yet and is the only compatible profile also counts as evidenced, so a password saved before this scheme, or just typed in, is tried at once; RFScout's Hotspots would not infer it;
- **Pick password** — compatible profiles exist, but more than one has evidence (ambiguous) or none has (unmatched);
- **Needs password** — no compatible profile;
- **Unsupported** — a security mode the station cannot join.

A Known or Inferred AP is eligible with that profile; a Pick password AP is not eligible until the user chooses a profile. **Try** (Join with profile) makes the chosen profile serve the next attempt on that AP only: the request is manual, bypasses the signal gates, and the choice is dropped when the attempt ends. While a choice is pending, the AP is not queued automatically.

A green or yellow check of a secured AP teaches the profile that was used the BSSID: it becomes the profile's newest learned BSSID and leaves any other profile, since an access point belongs to one password. A profile keeps up to 32 learned BSSIDs and forgets the oldest beyond that. A failed check teaches nothing.

**Match distance** (System → Checking & history: Off, 50, 100, 200 or 500 m; default 100 m) sets the GPS radius; Off disables location evidence, leaving only access points heard nearby. Profiles are stored as schema 2 records in internal LittleFS; a schema 1 record from earlier firmware is read with each profile's minimum security derived from its stored security and no learned BSSIDs, and is rewritten as schema 2 at the next change.

## Observation sessions

Each BSSID is independently tracked as currently observed, temporarily missed inside the grace window, or departed/prior session ended.

The current session rules are:

1. first visibility starts a session;
2. a completed scan containing the BSSID keeps the session active and resets the missed-scan counter;
3. one or two consecutive completed scans may miss the BSSID without ending the session;
4. the third consecutive miss ends the session; and
5. queue membership still requires presence in the latest completed scan, so pending automatic work disappears immediately on a missed scan even while the observation session remains inside its grace window.

Reappearance after a session has ended starts a new observation session.

## Live table capacity

The characterization service keeps at most 192 access points in memory. When a scan reports a new BSSID and the table is full, an entry that was not heard in this scan, is not being checked and has no pending manual request is recycled, chosen with RFScout's four admission tiers, lowest priority first:

1. open and OWE access points (kept longest);
2. Known or Inferred access points;
3. Pick password and Needs password access points;
4. Unsupported access points (recycled first).

Within a tier the access point unseen the longest goes first. When every entry was heard in this scan, the new BSSID is not tracked until room frees up. Recycling forgets only the in-memory entry; history, profiles and sightings are unaffected.

## Automatic characterization

Automatic characterization is intentionally aggressive enough to provide a rapid view of usable nearby networks while continuing to refresh passive observations. It runs only while **Auto check** is on (System → Checking & history, default on), and, while an SD card is mounted, only once the history journal has been read (the activity reads **History loading** until then), so a freshly booted device does not recheck networks it already verified.

An eligible BSSID may enter the automatic queue only when it is currently observed at **-80 dBm or stronger**. Automatic work remains BSSID-specific and single-flight.

For an eligible BSSID:

1. the first automatic attempt in an observation session becomes eligible once RSSI reaches at least -80 dBm;
2. if that attempt fails, Hotspotter records the RSSI at which the failed automatic attempt began;
3. the same BSSID becomes eligible for another automatic attempt in the same observation session only after its observed RSSI improves by at least **4 dB** from the most recent failed automatic-attempt RSSI;
4. each failed automatic retry establishes the new RSSI baseline for the next +4 dB gate; and
5. a successful green/yellow characterization ends automatic retries for that BSSID for the current session.

This RSSI-improvement gate is the retry/backoff mechanism. Hotspotter does not add a separate wall-clock retry delay for these same-session automatic retries.

Among queued automatic candidates, stronger currently observed RSSI is the primary scheduling signal so networks most likely to complete quickly are characterized first. Explicit/manual requests retain priority over the next automatic background request and are not blocked by the automatic -80 dBm/+4 dB gates, **Auto check** or the history load.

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

1. authenticate/associate through the shared Wi-Fi/connectivity services, pinned to the target BSSID, with the chosen profile's password, and refusing any security mode weaker than the one observed for it (WPA/WPA2 and WPA2/WPA3 transition networks accept WPA2). The station uses a fresh random, locally administered unicast MAC address for every characterization join; uploads and firmware updates restore the factory MAC, so a Home network that filters by MAC address keeps working;
2. complete DHCP/network configuration;
3. one observational NTP query (`pool.ntp.org`, 2.5-second receive timeout) through the joined network. It records the network's time and, when the device has a trusted clock, the difference from it; it never changes a valid clock. A device with no valid time adopts the answer, because the HTTPS check needs dates to verify certificates. A failed or missing answer does not change the result (RFScout makes such a result yellow);
4. one certificate-validated HTTPS request to Cloudflare's `/cdn-cgi/trace` endpoint; and
5. only when that request fails (a yellow result), an experimental **gateway camera hint**: one `HEAD /` over plain HTTP to the DHCP gateway on port 80, when the gateway is a unicast address on the joined subnet. It sends no credentials, follows no redirects and reads no body, and is bounded to 2.5 seconds (with a 4-second backstop). A `Server` or `WWW-Authenticate` header naming an IP camera, a network camera or ONVIF (as a whole word) is camera evidence; generic HTTP, an HTTP 401 or a media type is not. Every probe started writes a report with the parsed response headers to `/sdcard/hotspots/gateway_probes/` (newest 256 kept) for the Probes upload source. The hint is about the gateway only, never proof of a camera.

Each attempt, automatic or manual, is bounded by workflow timeouts rather than by the scheduling budget:

- **15 seconds** from the start of the attempt until the HTTPS request starts, covering association, DHCP and the NTP query (time spent while another connectivity client, a firmware update or an upload, holds the radio is not counted); reaching it ends the attempt as **Timed out**; and
- **10 seconds** for the HTTPS viability request, followed on a yellow result by at most the camera hint's own bound.

Each finished attempt writes one diagnostic console line with the BSSID and its outcome (green, yellow with the HTTPS error/status, or the failure reason), and, while the SD log is active, one `hotspot` log record with the BSSID, channel, RSSI, security, outcome, whether it was manual, whether NTP answered, the camera evidence flags and the Wi-Fi disconnect reason of a failed join. SSIDs, credentials and client or public IP addresses are not logged.

The sequence is intentionally bounded. Apart from the single gateway request after a yellow result, Hotspotter does not contact LAN hosts, scan subnets, probe arbitrary local devices, or walk unrelated services.

The Wi-Fi sniffer is off while the station associates and stays joined, so background packet capture pauses for the length of every attempt and resumes with the next passive scan (see [Architecture](ARCHITECTURE.md#packet-capture)).

## Status derivation

Green/yellow/red is domain state, not UI state.

- **Green** — association/DHCP succeeded and the verified Cloudflare HTTPS request returned HTTP 200.
- **Yellow** — association/DHCP succeeded but the verified HTTPS viability request did not pass, including the request failing to complete within its 10-second timeout.
- **Red / uncharacterized** — no usable successful characterization has been established for the AP.

Yellow records a meaningful intermediate connectivity result, but the current baseline does not classify the specific cause as captive portal, DNS restriction, TLS mismatch, or another restriction. The camera hint is shown beside yellow (**Limited, camera hint**) but does not change the status. The NTP result never changes the status.

Security type and profile/user-added state remain independent metadata; they do not directly choose the color status.

## Continuously visible green/yellow APs

A green/yellow AP that remains in one continuous observation session is not periodically associated/probed merely because time passes.

Hotspotter continues passive observation and presentation while preserving the validated result. Wall-clock age alone does not reopen automatic characterization.

## Departure and reappearance

When an AP is absent long enough to end its observation session, its successful characterization remains available in memory and, when already durably recorded, in SD history.

If the same BSSID later reappears:

1. historical green/yellow state is rehydrated from the most recently validated history identity of that BSSID with the same SSID and security;
2. a new observation session begins; and
3. the BSSID can again receive a first automatic attempt for the new session when it reaches the -80 dBm floor, regardless of retained historical green/yellow state; if that fresh attempt fails, same-session retries are gated by subsequent +4 dB RSSI improvements.

This leave/return transition is the current automatic freshness mechanism.

## Manual recharacterization

Three controls submit an explicit characterization request:

- **Check** on a Nearby network page targets the network's current representative BSSID;
- **Recheck this access point** on an access-point page targets that BSSID, and is offered only while it is currently observed and eligible; and
- **Try** on the Passwords page, and saving a password there, target the representative BSSID with that profile (see [Saved passwords](#saved-passwords)).

The `check` serial command requests one for the strongest currently observed BSSID of an SSID, and `cred` for the first retained BSSID of that SSID after saving a password.

A manual request:

- bypasses the automatic -80 dBm floor and +4 dB retry gate, **Auto check** and the history load;
- does not bypass network eligibility;
- does not preempt an already active characterization;
- is bounded by the same workflow timeouts as automatic attempts;
- is retained as the next manual request when another characterization is active, including when the same BSSID is already in flight; and
- runs before the next automatic background attempt.

## Failed recharacterization

A failed association/connection attempt does **not** replace an already validated green/yellow result with red.

The service keeps the outcome of the latest attempt per BSSID in memory, with its time, the number of attempts since start, and the Wi-Fi disconnect reason of a failed join: **Internet**, **Limited**, **Join failed** (association, authentication or DHCP failed), **Timed out** (the 15-second bound), or **Stopped** (the AP went out of range, lost its password, or the probe could not start). Presentation shows it on the access-point page, and as the row state of an uncharacterized AP whose last attempt failed. It is not persisted, and it never overwrites the last successful green/yellow characterization.

## Persistence semantics

Persistent characterization is historical knowledge, not proof that a network is currently visible or usable.

The history journal uses RFScout's Hotspots format: JSON Lines segments in `/sdcard/hotspots/history/` holding `characterization`, `location` and `summary` records. A BSSID enters it only after producing green or yellow characterization. Passive-only/red observations are not durable history.

History is kept per **identity**: one BSSID with one SSID, security mode and network configuration, numbered by a persistent `identity_id`. A characterization joins the existing identity of that BSSID/SSID/security whose recorded gateway, netmask, primary and secondary DNS and gateway MAC do not conflict with it (missing values never conflict; the most similar wins, and an ambiguous match starts a new identity). Otherwise it starts a new identity, so a router replaced behind the same access point does not inherit the old network's status, count or locations. Rehydration and the access-point page use the most recently validated identity of the BSSID/SSID/security.

Each identity preserves:

- BSSID, SSID and security mode;
- the latest validated status and validation time (no time is recorded while the clock is not set);
- the successful-characterization count;
- the latest successful RSSI and channel;
- netmask, gateway and DNS servers (a later check that lacks a value does not erase it);
- the gateway MAC address read from the station's ARP cache after a successful check, when present;
- the latest public egress IP reported by Cloudflare and the Cloudflare serving-colo code when available;
- the camera-hint evidence flags of the latest check;
- the NTP server time of the latest check and its difference from trusted local time, when the query answered; and
- the bounds of every location recorded for it, with the number of points; its location is the center of the bounds.

The client IP address assigned by DHCP is never stored (RFScout does not store it either).

A location record is written with every characterization made with a GPS fix, at the same point, and again whenever a characterized BSSID is heard with a fix at least 50 m from its identity's last recorded point. RFScoutWeb positions hotspots only from location, sighting and summary records, which is why a located characterization is always followed by a location record.

Gateway/netmask and gateway MAC also serve as network-identity evidence for grouping. The `characterization_grouping` helper splits one SSID/security group into separate networks only when BSSIDs that both have a piece of evidence disagree on it; absent evidence never splits a group. See [Architecture](ARCHITECTURE.md#logical-network) for placement of BSSIDs without evidence.

Failed-attempt summaries, broad passive first/last-seen statistics, and observation-session diagnostics are not persisted in the history journal.

## Sightings

Every observation of an eligible AP with a known SSID, or of one with a verified history, is also offered to the sightings journal, whether or not the AP was ever characterized. The journal keeps the first observation of each BSSID and later ones only after the device moved 50 m with a fresh GPS fix. It exists for RFScoutWeb's map, is written separately from the characterization history, and has no effect on eligibility, scheduling, status, or rehydration. See [Architecture](ARCHITECTURE.md#sd-journals).

## Shared connectivity interaction

Characterization consumes the shared connectivity service rather than owning the Wi-Fi station directly.

The connectivity service arbitrates product consumers. An RFScoutWeb upload, then a firmware update, take priority over characterization without changing characterization truth. While either is actively connecting or connected, characterization yields new scan/association work; if it has no usable candidate, passive scanning continues so a future green candidate can still be discovered. Active characterization waits/resumes through the shared ownership path, and the activity of a preempted attempt shows as **Paused**.

Networks explicitly added by the user are exposed as such so connectivity selection can prefer them where otherwise suitable.

## Policy summary

> Scan broadly, characterize strong eligible networks quickly, retry failed automatic attempts only after meaningful +4 dB signal improvement, preserve validated success across transient failures, and bound characterization time so passive observation remains fresh.
