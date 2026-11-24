# Hotspots

Hotspots is Hotspotter's view of durable successful characterization history, the second in the dock. Shared storage and persistence contracts are defined in [Architecture](../ARCHITECTURE.md#persistence-model); future history UX belongs in [Roadmap](../ROADMAP.md).

## Data source

The view reads the Hotspots history journal on the encrypted SD card (`/sdcard/hotspots/history/`, in RFScout's record format). Only durable yellow/green records are returned, one per **identity**: a BSSID with one SSID, security and network configuration. The same BSSID appears twice when it was verified on two different networks (for example a different gateway after the router was replaced). The model reloads the history at most every 5 seconds, then groups rows by SSID and security mode and splits a group into separate networks only where recorded evidence conflicts (see below).

At start, and after a card is inserted, the journal is read in the background. Until it has been read the top line shows **Loading N%**, and automatic checks wait (**History loading** in Nearby). A card whose journal still holds the single-file history of earlier firmware is migrated once while it loads; see [Architecture](../ARCHITECTURE.md#persistence-model).

If the history journal is unavailable, the view reports **History unavailable** (insert an SD card). An available but empty history reports **No verified hotspots yet**.

## List behavior

<img src="../assets/screens/hotspots.png" width="320" align="right" alt="Hotspots list: filter field, 32 nets and 82 APs, maple-net #1 (a Home, 5 m S) between two open networks, each with its distance" title="The Hotspots list">

The top line holds a filter field and the totals (`N nets • M APs`, where M counts identities). **BAD** follows when malformed journal lines were skipped while loading, and **SD!** (orange) while verified results wait in memory because the journal could not be written.

Each row groups durable history by SSID and security mode and shows:

- a status dot for the best status in the group;
- network name, with a `#N` suffix when the SSID/security group is split into several networks;
- **CAM** when a check of any member found a camera-like gateway, security mode, the number of identities, the number of successful checks, and the age of the newest validation;
- distance and direction to the nearest located member in that group when current GPS is available, in yellow; and
- for a Home network, a Home icon, with the distance after it in purple.

A group is split only when BSSIDs that both have gateway/netmask or gateway MAC evidence disagree; missing evidence never splits a group. A BSSID without evidence joins the network whose evidence-bearing members are nearest by location, or the largest network when it has no location. The same rule drives Nearby grouping; see [Architecture](../ARCHITECTURE.md#logical-network).

Groups with known distance are sorted nearest-first; groups without one follow, newest validation first. The parent distance is therefore a navigation aid to the closest known member; it is not a claim that every BSSID in the SSID/security group is at that location or that the network is currently visible. The list shows at most 80 groups.

## Filtering

Typing a printable key in the view, with no page open, focuses the filter and starts it; the list keeps only networks whose name contains the text, ignoring case. Backspace deletes in the filter. With no match, the view reads **No match**. The digits `1`-`6` switch views while the filter is not focused, so a filter cannot start with a digit; once it is focused, digits are text. Tapping the field also focuses it.

## Network page

<img src="../assets/screens/hotspot-network.png" width="320" align="right" alt="Hotspots network page: Internet verified, 6 access points, 271 successful checks, Nearest AP 1 m SW, and Home: remove" title="A Hotspots network page for a Home">

Selecting a row opens a page for the group rather than synthesizing one representative hotspot. It shows **Internet verified** or **Joined, limited**, the name, security, access-point (identity) count and successful-check count, and the distance to the nearest AP.

Below it, a Home button:

- **Set as Home** makes the network a Home from its history, wherever the device is now: its access points, the first recorded gateway/netmask and gateway MAC, and the first member's location are copied (**Home saved**). It is enabled only when a saved password has joined one of its access points; otherwise it reads **Home needs a saved password**;
- **Home: remove** removes a Home (**No longer a Home network**).

Either action closes the page. At most 4 Homes are kept (**Up to 4 Home networks**). See [Sync](SYNC.md#home-networks).

**ACCESS POINTS** lists up to 32 identities, nearest first with a fix, each with its own:

- green/yellow status dot;
- BSSID;
- public egress IP and Cloudflare colo when the successful characterization obtained them, or **no egress**, and the last successful RSSI; and
- distance/direction to its own location when current GPS is available.

Selecting a BSSID opens the same access-point page used by [Nearby](NEARBY.md#access-point-page), populated from durable history: the stored network configuration (including gateway MAC when recorded), public IP, Cloudflare colo, validation time, success count, last successful RSSI, location and point count, network time difference, gateway hint and identity number. The historical page is read-only and therefore has no **Recheck**.

## Locations

Each identity keeps the bounds of every location recorded for it; its location is the center of those bounds. A location is recorded with every check made with a GPS fix, and again whenever the access point is heard with a fix at least 50 m from the identity's last recorded point, so an access point checked without a fix gets a location the next time it is heard with one. RFScoutWeb places hotspots on its map from these location records.

## Current limitations

- Failed-attempt summaries are not durable or shown here.
- Grouping assumes same-SSID/security BSSIDs are one network unless evidence conflicts. BSSIDs never characterized, or characterized before gateway MAC capture existed, provide little or no evidence, so unrelated networks can still share a row until they are characterized. The access-point page preserves the underlying evidence.
- HESSID/802.11u and 802.11r mobility-domain grouping evidence are not yet used.
- While the journal loads, the empty list reads **No verified hotspots yet** under the **Loading N%** line.
- **Set as Home** stays disabled for an open network, which has no saved password; mark an open Home from Nearby.
