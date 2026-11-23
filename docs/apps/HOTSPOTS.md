# Hotspots

Hotspots is Hotspotter's read-only view of durable successful characterization history, the second in the dock. Shared storage and persistence contracts are defined in [Architecture](../ARCHITECTURE.md); future history UX belongs in [Roadmap](../ROADMAP.md).

## Data source

The view reads the append-only JSONL characterization history on the encrypted SD card. Only durable yellow/green BSSID records are returned. The model reloads the history at most every 5 seconds, then groups rows by SSID and security mode and splits a group into separate networks only where recorded evidence conflicts (see below).

If the history journal is unavailable, the view reports **History unavailable** (insert an SD card). An available but empty history reports **No verified hotspots yet**.

## List behavior

The top line holds a filter field and the totals (`N networks • M APs`). Each row groups durable BSSID history by SSID and security mode and shows:

- a status dot for the best status in the group;
- network name, with a `#N` suffix when the SSID/security group is split into several networks;
- security mode, the number of durable BSSIDs, the number of successful checks, and the age of the newest validation;
- distance and direction to the nearest located BSSID in that group when current GPS is available; and
- a purple Home icon when the network is a Home.

A group is split only when BSSIDs that both have gateway/netmask or gateway MAC evidence disagree; missing evidence never splits a group. A BSSID without evidence joins the network whose evidence-bearing members have the nearest location centroid, or the largest network when it has no location. The same rule drives Nearby grouping; see [Architecture](../ARCHITECTURE.md#logical-network).

Groups with known distance are sorted nearest-first; groups without one follow, newest validation first. The parent distance is therefore a navigation aid to the closest known member; it is not a claim that every BSSID in the SSID/security group is at that location or that the network is currently visible. The list shows at most 80 groups.

## Filtering

Typing a printable key in the view, with no page open, focuses the filter and starts it; the list keeps only networks whose name contains the text, ignoring case. Backspace deletes in the filter. With no match, the view reads **No match**. The digits `1`-`5` switch views while the filter is not focused, so a filter cannot start with a digit; once it is focused, digits are text. Tapping the field also focuses it.

## Network page

Selecting a row opens a page for the group rather than synthesizing one representative hotspot. It shows **Internet verified** or **Joined, limited**, the name, security, BSSID count and successful-check count, and the distance to the nearest AP. **ACCESS POINTS** lists up to 32 durable BSSIDs, nearest first with a fix, each with its own:

- green/yellow status dot;
- BSSID;
- public egress IP and Cloudflare colo when the successful characterization obtained them, or **no egress**, and the last successful RSSI; and
- distance/direction to its own successful-characterization location centroid when current GPS is available.

Selecting a BSSID opens the same access-point page used by [Nearby](NEARBY.md#access-point-page), populated from durable history: the stored network configuration (including gateway MAC when recorded), public IP, Cloudflare colo, validation time, success count, last successful RSSI, and successful-characterization location centroid. The historical page is read-only and therefore has no **Recheck**.

Durable location data comes from successful green/yellow characterization samples. A BSSID characterized without a GPS fix receives one backfilled sample from its first later observation with a valid fix, so it can still show distance and a location centroid. The journal does not retain every passive GPS observation.

## Current limitations

- Failed-attempt summaries are not durable or shown here.
- Broader passive first/last-seen history and geographic bounds are not persisted in the history journal.
- Grouping assumes same-SSID/security BSSIDs are one network unless evidence conflicts. BSSIDs never characterized, or characterized before gateway MAC capture existed, provide little or no evidence, so unrelated networks can still share a row until they are characterized. The access-point page preserves the underlying evidence.
- HESSID/802.11u and 802.11r mobility-domain grouping evidence are not yet used.
- The empty-filter hint says **Backspace clears the filter**; Backspace deletes one character at a time.
