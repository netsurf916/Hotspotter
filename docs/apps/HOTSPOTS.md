# Hotspots

Hotspots is Hotspotter's read-only view of durable successful characterization history. Shared storage and persistence contracts are defined in [Architecture](../ARCHITECTURE.md); future history UX belongs in [Roadmap](../ROADMAP.md).

## Data source

The tab reads the SD-backed append-only JSONL characterization history. Only durable yellow/green BSSID records are returned. History is sorted green-first, then by newest validation time, before the UI groups rows by SSID and security mode and splits a group into separate networks only where recorded evidence conflicts (see below).

If the history journal is unavailable, the screen reports **SD HISTORY UNAVAILABLE**. An available but empty history reports **NO KNOWN HOTSPOTS**.

## List behavior

Each row groups durable BSSID history by SSID and security mode and shows:

- network name, with a `#N` suffix when the SSID/security group is split into several networks;
- security mode;
- distance/direction to the nearest located BSSID in that group when current GPS is available; and
- number of durable BSSIDs represented by the group.

A group is split only when BSSIDs that both have gateway/netmask or gateway MAC evidence disagree; missing evidence never splits a group. A BSSID without evidence joins the network whose evidence-bearing members have the nearest location centroid, or the largest network when it has no location. The same rule drives Live grouping; see [Architecture](../ARCHITECTURE.md#logical-network).

Groups with known distance are sorted nearest-first. The parent distance is therefore a navigation aid to the closest known member; it is not a claim that every BSSID in the SSID/security group is at that location or that the network is currently visible.

## Detail behavior

Selecting a grouped row opens a scrollable BSSID list rather than synthesizing one representative hotspot. Each durable BSSID keeps its own:

- green/yellow status;
- BSSID;
- distance/direction to its own successful-characterization location centroid when current GPS is available; and
- public egress IP when the successful characterization obtained one.

Selecting a BSSID opens the same full BSSID-detail presentation used by the Live surface, populated from durable history. Historical detail includes the stored network configuration (including gateway MAC when recorded), public IP, Cloudflare colo, validation time, success count, last successful RSSI, and successful-characterization location centroid. The historical path is read-only and therefore does not expose **RECHECK**.

Durable location data comes from successful green/yellow characterization samples. A BSSID characterized without a GPS fix receives one backfilled sample from its first later observation with a valid fix, so it can still show distance and a location centroid. The journal does not retain every passive GPS observation.

## Current limitations

- Failed-attempt summaries are not durable or shown here.
- Broader passive first/last-seen history and geographic bounds are not persisted.
- Grouping assumes same-SSID/security BSSIDs are one network unless evidence conflicts. BSSIDs never characterized, or characterized before gateway MAC capture existed, provide little or no evidence, so unrelated networks can still share a row until they are characterized. The BSSID detail preserves the underlying evidence.
- HESSID/802.11u and 802.11r mobility-domain grouping evidence are not yet used.
