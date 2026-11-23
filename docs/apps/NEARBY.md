# Nearby

Nearby is Hotspotter's current nearby-network observation and characterization view, the first in the dock. Shared radio, characterization, memory, persistence, and connectivity contracts are defined in [Architecture](../ARCHITECTURE.md); characterization policy is defined in [Characterization policy](../CHARACTERIZATION.md). Future Wi-Fi behavior belongs in [Roadmap](../ROADMAP.md).

## Summary line

The top line shows the number of listed networks, how many are green (check mark) and yellow (warning sign), and on the right the network being checked (`⟳ SSID`) or **Scanning** while a passive scan runs. With nothing listed, the view shows **Listening for networks**.

## List behavior

The list is a presentation projection over retained BSSID-specific characterization state. It shows at most 64 networks.

- Named APs with the same SSID and advertised security mode are grouped into one row, unless characterization evidence shows they are different networks: BSSIDs that both have gateway/netmask or gateway MAC evidence and disagree are split into separate rows labelled `SSID  #1`, `SSID  #2`, … (numbered by size). Missing evidence never splits a row; an unevidenced BSSID joins the network whose evidence-bearing members it was last observed nearest to, or the largest network when no location is available. See [Architecture](../ARCHITECTURE.md#logical-network).
- The group representative prefers a currently observed BSSID, then stronger characterization status, then stronger RSSI.
- Rows are sorted currently observed first, then by status (green, yellow, red), then by RSSI.
- Hidden SSIDs remain internal and are omitted from the list unless an authoritative AP-originated probe response exposes the SSID for the matching BSSID. Once exposed, that SSID is retained for the BSSID across later scans that report only the hidden beacon, until a different SSID or security mode is observed for it.
- Client probe requests are not treated as authoritative AP identity evidence.
- Recently absent groups may remain listed according to the persisted **Keep unseen** and **...within** retention settings (System → Display & lists). A BSSID is considered currently observed only when it appeared in the latest completed scan; a retained-but-absent row shows its name dimmed, hollow signal bars and **gone** instead of presenting stale RSSI as current.

The default retention limits are 90 seconds and 150 meters when usable current/last-observation GPS data exists. These settings affect presentation only; they do not redefine observation truth, characterization scheduling, or connectivity selection.

Each row shows:

- a colored stripe: green, yellow, or red for the representative's status, blue while a member is being checked, faint when not yet characterized;
- the network name;
- security, the AP count when more than one, and a state: the check in progress, the status (**Internet**, **Limited**, **No Internet**), a gate or queue state for an uncharacterized network, **Needs password**, **Not eligible** or **Unchecked**;
- a Home icon (purple) for a Home network, or a check mark for a secured network with a saved password;
- signal bars and the RSSI.

## Characterization activity

Activity comes from the characterization engine. A row shows the most advanced activity among its members.

- **Waits for -80 dBm** (or another threshold such as **Waits for -74 dBm**): automatic characterization is signal-gated until RSSI reaches that threshold.
- **Queued**: eligible characterization is queued.
- **Joining**: association and DHCP/connectivity establishment.
- **HTTPS check**: the certificate-validated outbound Cloudflare probe is running.
- **Paused**: characterization is preempted while a firmware update holds the radio. While an upload holds it, the activity reads **Joining**.

TLS is not shown as a separate state because it is internal to the HTTPS probe rather than an independently tracked engine stage.

## Network page

Selecting a row opens the network page:

- a status pill (**Checking** while a member is checked), signal bars and RSSI of the representative;
- the name (with `#N` when split), security, AP count and channel;
- an activity line: the current activity, or **Verified HTTPS reachability** (green) or **Joined, HTTPS check failed** (yellow);
- three actions: **Add password** / **Password**, **Check**, and **Set Home** / **Home**;
- **ACCESS POINTS**: up to 24 retained BSSIDs, observed and strongest first. Each row has a status dot, the BSSID, RSSI, channel and IEEE manufacturer (with local/randomized and unknown fallbacks), or **not heard**, and the AP's activity or status.

**Check** submits an explicit characterization request for the network's current representative BSSID. It is enabled while that AP is eligible and no member is being checked; the toast says **Recheck queued** or **Recheck not possible now**.

If every member disappears, the page stays open and the status reads **Out of range**.

Grouping remains presentation-only: the characterization service continues to own independent BSSID-specific observation sessions, status, retries, and evidence.

## Access-point page

Selecting a BSSID opens its page, titled with the BSSID:

- the AP's status, SSID, manufacturer, RSSI and channel (or the last RSSI when not currently heard), and its activity, **Idle** or **Not eligible**;
- **Recheck this access point**, which requests a manual check of exactly this BSSID. It is enabled while the AP is currently observed, eligible and not already being checked;
- **LAST VERIFIED NETWORK**: the durable SD history of this BSSID: security, client IP, netmask, gateway, gateway MAC (when recorded), DNS servers, public IP, Cloudflare colo, validation time, successful checks and the location centroid. Without a durable record it reads **No verified characterization on the SD card yet**.

The same page, read-only and without **Recheck**, is used by [Hotspots](HOTSPOTS.md).

## Passwords

**Add password** is enabled for secured networks (not open or OWE). It opens a one-line text page with the keyboard: the password is masked, with an eye button to show it and **Clear** to empty the field. Enter or **Save** saves. When a profile already exists, the button reads **Password** and the page opens with the stored password so it can be corrected or replaced.

Saving a password updates the SSID/security profile, re-evaluates eligibility and requests a manual check of the network's representative AP; the toast reads **Password saved - checking network**. If that BSSID is already being checked, the request is retained for one manual rerun after the in-flight attempt finishes.

Saving an empty password removes the SSID/security profile (**Password forgotten**). Without a profile, secured APs in that group are no longer eligible: any queued or pending manual recheck is dropped, an attempt already in flight ends without recording a result, and no recheck is requested. Previously validated green/yellow results and SD history are kept. Split `#N` networks with the same SSID/security share one profile.

Profiles are stored in internal LittleFS through `profile_service` and currently contain a stable ID, SSID, security mode, password, and user-added flag. The current profile service is bounded to 32 profiles. Profile passwords are serialized as plaintext JSON inside the internal LittleFS record (flash encryption is not enabled by this project baseline), and the password page can display the stored password. Credentials are not written to the SD card or normal logs.

## Home

**Set Home** marks the network as a Home for automatic upload. It is enabled for open networks and for secured networks with a saved password. The toast reads **Home saved - uploads start when you are here**; marking the network you are at counts as this visit's arrival, so with **Upload at Home** on an upload starts right away. Tapping **Home** on a Home network removes it. At most 4 Homes can be kept. See [Sync](SYNC.md#home-networks).

## Current limitations

- Dedicated captive-portal classification and richer probe evidence are not implemented; yellow always reads **Limited**.
- There is no profile management list; a profile can be forgotten only from its network's password page while that network is listed in Nearby, or with the `cred` serial command.
- The access-point page shows evidence from the SD history only; without a card it shows none, even for an AP characterized in this session.
- Saving an empty password on a network with no profile still shows **Password forgotten**.
