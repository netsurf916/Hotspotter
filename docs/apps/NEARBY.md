# Nearby

Nearby is Hotspotter's current nearby-network observation and characterization view, the first in the dock. Shared radio, characterization, memory, persistence, and connectivity contracts are defined in [Architecture](../ARCHITECTURE.md); characterization policy is defined in [Characterization policy](../CHARACTERIZATION.md). Future Wi-Fi behavior belongs in [Roadmap](../ROADMAP.md).

## Summary line

<img src="../assets/screens/nearby.png" width="320" align="right" alt="Nearby list: 4 networks, one green; gateway-w with a Home icon reads Internet, couscousorbi has a saved password and waits for -80 dBm" title="The Nearby list">

The top line shows the number of listed networks, how many are green (check mark) and yellow (warning sign), and on the right the network being checked (`⟳ SSID`) or **Scanning** while a passive scan runs. With nothing listed, the view shows **Listening for networks**.

## List behavior

The list is a presentation projection over retained BSSID-specific characterization state. It shows at most 64 networks. The characterization service itself keeps at most 192 access points; past that, the access point least worth keeping that is not currently heard is forgotten (see [Characterization policy](../CHARACTERIZATION.md#live-table-capacity)).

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
- security, the AP count when more than one, and a state: the check in progress, the status (**Internet**, **Limited**, or **Limited, camera hint** when this session's check found a camera-like gateway), a gate or queue state for an uncharacterized network, a password state (**Needs password**, **Pick password**, **Unsupported**), the outcome of a failed last attempt (**Join failed**, **Timed out**) or **Unchecked**;
- a Home icon (purple) for a Home network, or a check mark for a secured network whose access point has a saved password to use (known or inferred, see [Passwords](#passwords));
- signal bars and the RSSI.

## Characterization activity

Activity comes from the characterization engine. A row shows the most advanced activity among its members.

- **Waits for -80 dBm** (or another threshold such as **Waits for -74 dBm**): automatic characterization is signal-gated until RSSI reaches that threshold.
- **History loading**: automatic checks wait until the Hotspots history on the SD card has been read (see [Hotspots](HOTSPOTS.md#data-source)).
- **Queued**: eligible characterization is queued.
- **Joining**: association and DHCP/connectivity establishment.
- **Network time**: the observational NTP query after DHCP.
- **HTTPS check**: the certificate-validated outbound Cloudflare probe is running.
- **Gateway hint**: after a failed HTTPS check, the short request to the gateway that looks for a camera.
- **Paused**: characterization is preempted while an upload or a firmware update holds the radio.

TLS is not shown as a separate state because it is internal to the HTTPS probe rather than an independently tracked engine stage. With **Auto check** off (System → Checking & history), no network waits or queues by itself; only **Check**, **Recheck this access point** and **Try** start a check.

## Network page

<img src="../assets/screens/network.png" width="320" align="right" alt="Network page while a member is checked: Checking pill, Joining, and the Password, Check (disabled) and Home buttons" title="A network page during a check">

Selecting a row opens the network page:

- a status pill (**Checking** while a member is checked), signal bars and RSSI of the representative;
- the name (with `#N` when split), security, AP count and channel;
- an activity line: the current activity, or **Verified HTTPS reachability** (green) or **Joined, HTTPS check failed** (yellow);
- three actions: the password button, **Check**, and **Set Home** / **Home**;
- **ACCESS POINTS**: up to 24 retained BSSIDs, observed and strongest first. Each row has a status dot, the BSSID, RSSI, channel and IEEE manufacturer (with local/randomized and unknown fallbacks), or **not heard**, and the AP's activity or status.

The password button reads **Add password** when no saved password has this name and security, **Pick password** when saved passwords exist but none (or more than one) can be chosen for the representative access point, **Passwords** when several are saved, and **Password** when one is used. It is enabled for secured networks Hotspotter can join (not open, OWE, 802.1X enterprise or WAPI).

**Check** submits an explicit characterization request for the network's current representative BSSID. It is enabled while that AP is eligible and no member is being checked; the toast says **Recheck queued** or **Recheck not possible now**.

If every member disappears, the page stays open and the status reads **Out of range**.

Grouping remains presentation-only: the characterization service continues to own independent BSSID-specific observation sessions, status, retries, and evidence.

## Access-point page

<img src="../assets/screens/access-point.png" width="320" align="right" alt="Access-point page titled with the BSSID: Internet pill, manufacturer, RSSI and channel, Waits for -80 dBm, and Recheck this access point" title="An access-point page">

Selecting a BSSID opens its page, titled with the BSSID:

- the AP's status, SSID, manufacturer, RSSI and channel (or the last RSSI when not currently heard);
- its activity, or its password state (**Known**, **Inferred**, **Pick password**, **Needs password**, **No password**, **Unsupported**) followed by the last attempt this power cycle and its age, for example **Known • last: Join failed (reason 15), 3m ago**. The reason is the Wi-Fi disconnect reason of a failed join;
- **Recheck this access point**, which requests a manual check of exactly this BSSID. It is enabled while the AP is currently observed, eligible and not already being checked;
- **LAST VERIFIED NETWORK**: the durable SD history of this BSSID: security, netmask, gateway, gateway MAC (when recorded), DNS servers, public IP, Cloudflare colo, validation time, successful checks, the location (center of its location bounds) with the number of points, the network time difference when the NTP query answered (**+2 s from local**, or **answered (unscored)** when the device had no trusted clock), **Gateway hint: camera-like banner (tentative)** when the gateway looked like a camera, and the history identity number. Without a durable record it reads **No verified characterization on the SD card yet**.

The same page, read-only and without **Recheck**, is used by [Hotspots](HOTSPOTS.md).

## Passwords

<img src="../assets/screens/passwords.png" width="320" align="right" alt="Passwords page: Password 1, the one used here, WPA2 or stronger, joined 2 access points, with Try, Edit and a trash button, then Add another password" title="The Passwords page of a network">

Hotspotter can keep several saved passwords for one network name, because unrelated networks often share a name (a café chain, a default router name). Each saved password learns the access points it has joined, so the right one is tried. How one is chosen for an access point is defined in [Characterization policy](../CHARACTERIZATION.md#saved-passwords).

The password button opens a password editor straight away when no password is saved for this name and security. Otherwise it opens **Passwords**, which names the representative's password state and lists up to 8 compatible saved passwords. Each card shows **Password N** (green with a check mark when it is the one used here), its minimum security (**WPA2 or stronger**) and how many access points it has joined, with three buttons:

- **Try** checks the representative access point now with this password, whatever its evidence, and closes the page (**Checking with this password** or **Check not possible now**);
- **Edit** opens the editor with the stored password; the access points it learned are kept;
- the trash button forgets this password at once (**Password forgotten**) and closes the page.

**Add another password** opens an empty editor and saves a new, separate password for the name.

The editor is a one-line text page with the keyboard: the password is masked, with an eye button to show it and **Clear** to empty the field. Enter or **Save** saves the password and checks the representative access point with it. An empty password is not saved (**Empty password not saved**); forget a password with its trash button, or in System → [Saved passwords](SYSTEM.md#saved-passwords). When 32 passwords are saved already, saving shows **Could not save: 32 passwords saved already**.

A green or yellow check of a secured access point teaches the password that was used this BSSID (and removes it from any other password), so the access point is **Known** from then on. A check that fails teaches nothing.

Forgetting a password re-evaluates eligibility: secured APs that have no other usable password leave the queue, a pending manual recheck is dropped, and an attempt already in flight ends without recording a result. Previously validated green/yellow results and SD history are kept.

Profiles are stored in internal LittleFS through `profile_service`: a stable ID, the SSID, the security it was first saved for and the minimum security it accepts, the password, a user-added flag, and up to 32 learned BSSIDs (learning another forgets the oldest). The service keeps at most 32 profiles. Profile passwords are serialized as plaintext JSON inside the internal LittleFS record (flash encryption is not enabled by this project baseline), and the password pages can display the stored password. Credentials are not written to the SD card or normal logs.

## Home

**Set Home** marks the network as a Home for automatic upload. It is enabled for open networks and for secured networks with a password to use. The toast reads **Home saved - uploads start when you are here**; marking the network you are at counts as this visit's arrival, so with **Upload at Home** on an upload starts right away. Tapping **Home** on a Home network removes it. At most 4 Homes can be kept. A network found in Hotspots can also be made a Home there. See [Sync](SYNC.md#home-networks).

## Current limitations

- Dedicated captive-portal classification is not implemented; yellow reads **Limited** (or **Limited, camera hint**).
- **Limited, camera hint** reflects only a check made since the last restart; after a restart the hint is shown in [Hotspots](HOTSPOTS.md) only.
- The access-point page shows evidence from the SD history only; without a card it shows none, even for an AP characterized in this session.
- The last-attempt outcome is kept in memory only and is lost on restart.
- **Set Home** is also enabled for 802.1X enterprise and WAPI networks, which Hotspotter cannot join.
- A password card's minimum security reads **WEP or stronger** for a WEP password, which is used on WEP networks only.
