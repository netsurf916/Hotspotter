# Hotspots

Hotspots is Hotspotter's read-only view of durable successful characterization history. Shared storage and persistence contracts are defined in [Architecture](../ARCHITECTURE.md); future history UX belongs in [Roadmap](../ROADMAP.md).

## Data source

The tab reads the SD-backed append-only JSONL characterization history. Only durable yellow/green BSSID records are returned. History is sorted green-first, then by newest validation time, before the UI groups rows by SSID and security mode.

If the history journal is unavailable, the screen reports **SD HISTORY UNAVAILABLE**. An available but empty history reports **NO KNOWN HOTSPOTS**.

## List behavior

Each grouped row shows:

- green/yellow status;
- network name;
- distance/direction when current GPS and historical location data are available; and
- number of BSSIDs represented by the group.

Distance is calculated against the nearest BSSID history entry in the group that has location data; it is not a claim that the network is currently visible.

## Detail behavior

The current detail screen shows:

- SSID;
- representative BSSID;
- status and grouped AP count;
- aggregate successful-characterization count across the group;
- representative last successful RSSI;
- representative validation time;
- current distance/direction to the nearest located member when GPS is available; and
- the selected historical entry's aggregate location centroid.

Durable location data currently comes from successful green/yellow characterization samples. The journal does not retain every passive GPS observation.

## Current limitations

- Failed-attempt summaries are not durable or shown here.
- Broader passive first/last-seen history and geographic bounds are not persisted.
- Geographic sums currently remain attached to a BSSID across an SSID/security or material network-configuration epoch reset, so a reused/reconfigured BSSID can temporarily carry location history from the prior epoch.
- Grouping is label-based SSID/security grouping, not proof that BSSIDs belong to one physical or administrative network.
