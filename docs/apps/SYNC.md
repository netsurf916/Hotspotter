# Sync

Sync sends what Hotspotter recorded to an RFScoutWeb server and manages Home networks, where uploads start by themselves. It is the fifth view in the dock. The upload client and Home service are defined in [Architecture](../ARCHITECTURE.md#rfscoutweb-upload); future sync work belongs in [Roadmap](../ROADMAP.md).

## Server card

<img src="../assets/screens/sync.png" width="320" align="right" alt="Sync server card: RFScoutWeb Approved, null.link/rfscout/, device ID and token fingerprint, Done: 14 records, 1 capture, and Upload now" title="The Sync view after an upload">

- **RFScoutWeb** with the enrollment state: **Approved** (green), **Pending** or **Busy** (yellow), **Revoked** or **Conflict** (red), **Not enrolled** (grey).
- The server address without `https://`, for example `null.link/rfscout/`.
- The device ID (`hotspotter-` and the 12 hex digits of the base MAC) and **Token** with the token fingerprint `xxxx-xxxx-xxxx-xxxx`. The server shows the same fingerprint for a pending device; compare them before approving.
- The current message, a progress bar while a run is active (capture progress while captures are sent), the counts (source being sent, records sent, records new to the server, captures sent of found), and **Last sync … ago • N records** or **Never synced**.

**Upload now** starts a manual run; while a run is active the button reads **Stop upload**. The status bar shows an upload arrow while a run is active: blinking blue, yellow while waiting to retry.

## A run

1. **Joining a network** (or **Joining Home** for an automatic run), then **Joining SSID**. A manual run uses the best validated green network in range; an automatic run joins the Home access point that was heard. Uploads join with the device's own MAC address, so a network that admits only known devices keeps working; checks use a random one (see [Characterization policy](../CHARACTERIZATION.md#characterization-sequence)).
2. **Setting the clock**, when the device has no valid time: an SNTP request over the joined network.
3. **Enrolling**: the device knocks on the server with its token.
4. **Approved; preparing**, then each enabled source in turn: Hotspots, Sightings, Track, LoRa, Probes, Captures (**Capture 2/5 40%**), Logs.
5. **Up to date**, **Done: N records** or **Done: N records, M captures**.

The first run with a new server ends with **Waiting for approval - fingerprint …**. Approve the device on the server, then run **Upload now** again; the device does not poll for the approval.

A failed attempt shows its reason and the retry, for example **Join timed out; retry 2/8 in 15s**. Attempts are retried after 15, 30, 60 and then 120 s, up to 8 attempts; then the message reads **Gave up: …**. Common reasons:

- **No usable network in range** (manual) or **Home not in range** (automatic);
- **Could not join SSID**, **Join timed out**, **Network lost**;
- **No network time**;
- **No SD card**, **SD read failed**, **SD write failed**;
- **Server busy: too many pending** (HTTP 503), an HTTP error, **Capture digest mismatch**.

These end the run without retry: **Revoked by the server**, **Conflict: an admin must Remove it** (HTTP 409; an administrator must remove the pending entry on the server), and **Not this Home** (the joined network's gateway does not match the Home).

Every source resumes where the server last acknowledged it, so an interrupted run loses nothing; the next run sends only what is new. Records the server already has are counted as sent but not as new.

## What to send

<img src="../assets/screens/what-to-send.png" width="320" align="right" alt="What to send: switches for Hotspots, Sightings, Track and Captures, each with a one-line description, all on" title="What to send">

**What to send**, below the Home card, turns sources on or off (all on by default; a source added by a firmware update starts on, even where the others were turned off):

| Source | Sends |
| --- | --- |
| Hotspots | Verified networks from the Hotspots history journal: status, gateway, DNS, egress, NTP and camera-hint evidence, and the locations RFScoutWeb places them at |
| Sightings | Where eligible access points were heard |
| Track | GPS breadcrumbs, one file per day |
| Captures | PCAPNG segments, sent whole once closed. A run first closes the open segment, so everything recorded so far is sent |
| Probes | Gateway camera-hint reports (the response headers as received), one record per report |
| Logs | The device's own JSON logs, sent last because they are the largest |
| LoRa | Every packet in the [LoRa](LORA.md#journal) journal, as `lora_packet` records for RFScoutWeb's LoRa map layer |

A source turned off keeps its progress; turned on again, it sends everything recorded since. A change applies to the next run. Saved passwords never leave the device. The upload token is sent only to the configured server, as the device's credential.

## Server address

<img src="../assets/screens/server.png" width="320" align="right" alt="RFScoutWeb server page: a one-line field holding https://null.link/rfscout/, a hint, and Clear and Save buttons" title="Editing the server address">

**Server**, beside **What to send**, opens **RFScoutWeb server**, a one-line text page with the keyboard that edits the RFScoutWeb endpoint, by default `https://null.link/rfscout/`. **Clear** empties the field; Enter or **Save** saves it (**Server saved**), and Back leaves it unchanged. Only `https://` addresses are accepted (otherwise **Use an https:// address**); a missing trailing `/` is added. The address cannot change while a run is active. Each server keeps its own enrollment and its own upload progress on the card, so switching back and forth does not resend everything.

## Home networks

A Home is a network where the device sits for long periods, such as home or the office. Mark one from its network page in Nearby (**Set Home**), where open networks and secured networks with a password to use can be marked, or from its network page in [Hotspots](HOTSPOTS.md#network-page) (**Set as Home**), which works away from the network and needs a saved password that has joined one of its access points. Up to 4 Homes are kept.

The **Home** card shows the Home state (**None set**, **Away**, **Here**, **Here - syncing**, **Here - synced**, **Here - awaiting approval**, **Here - sync failed**, **Here - battery below N%**), the list of Homes (**here** for the present one, otherwise its AP count), and two settings:

- **Upload at Home** (default on): join and upload when a Home is reached.
- **Battery floor** (Off, 10-90%, default 20%): an automatic upload waits while the battery is below this, unless the pack reads 4.15 V or more (charging or full).

<img src="../assets/screens/home.png" width="320" align="right" alt="Home page for gateway-w: its recorded access points, a note that uploads start when one is heard and the gateway matches, and Remove Home" title="A Home's page">

Selecting a Home shows its security, access-point count, gateway, gateway MAC and location, then the BSSIDs of its recorded access points and a note on how uploads start, and offers **Remove Home**.

How a Home is detected:

- The Home is **present** while one of its recorded access points is heard at -85 dBm or stronger, or while the device is joined to one. An access point with the same name and security also counts when a GPS fix no older than 10 s puts the device within 300 m of the Home. A fresh fix more than 300 m away rules the Home out, even for a recorded access point.
- The Home counts as **left** 90 s after it was last heard. Coming back within five minutes of leaving is the same visit.
- On each new visit, with **Upload at Home** on and the battery above the floor, one automatic upload starts. It joins the strongest Home access point heard, then checks that the gateway and subnet, and the gateway MAC when known, match what the Home recorded. A new access point of the same Home is learned when the gateway matches.
- An automatic upload that could not start (for example without an SD card, or while the previous run is still stopping) is tried again at the next one-second poll.
- Any run that finishes approved and successful while a Home is present, including **Upload now**, marks the visit as synced, and no automatic upload follows.
- Marking the network you are at counts as this visit's arrival.
- Leaving stops an automatic upload that is still running.
- With **Pause at Home** on (Capture settings), capture pauses while a Home is present.

The status bar shows a purple Home icon while a Home is present, yellow while the upload waits for the battery.

## Current limitations

- The device does not poll for enrollment approval; a run after approval is needed.
- One automatic upload is started per visit, whatever its outcome. A run that waits for approval or gives up is not repeated until the next visit.
- An automatic upload that cannot start is retried, and logged, every second until it starts or the Home is left.
- A manual upload needs a validated green network in range; it does not use a Home that is only yellow.
- Homes are matched by SSID and security mode; renaming the network or changing its security needs a new Home.
- Saving the server address while a run is active is refused with the same **Use an https:// address** toast as an invalid address.
