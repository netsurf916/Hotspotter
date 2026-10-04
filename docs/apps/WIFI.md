# Live

Live is Hotspotter's current nearby-network observation and characterization surface. Shared radio, characterization, memory, persistence, and connectivity contracts are defined in [Architecture](../ARCHITECTURE.md); characterization policy is defined in [Characterization policy](../CHARACTERIZATION.md). Future Wi-Fi behavior belongs in [Roadmap](../ROADMAP.md).

## Characterization activity

The far-right **CHAR** column exposes the characterization engine's current per-network activity. For grouped SSID/security rows, it shows the highest-priority active state among retained BSSIDs in the group.

- `< -80` (or another threshold such as `< -74`) means automatic characterization is signal-gated until RSSI reaches that threshold.
- `Q` means eligible characterization is queued.
- `JOIN` covers association and DHCP/connectivity establishment.
- `HTTPS` means the certificate-validated outbound Cloudflare probe is running.
- `PRE` means characterization is temporarily preempted by another connectivity consumer.
- blank means no characterization action or signal gate currently applies.

The column intentionally does not expose a separate TLS state because TLS is currently internal to the HTTPS probe rather than an independently tracked engine stage.

## List behavior

The list is a presentation projection over retained BSSID-specific characterization state.

- Named APs with the same SSID and advertised security mode are grouped into one row.
- The group representative prefers a currently observed BSSID, then stronger characterization status, then stronger RSSI.
- Hidden SSIDs remain internal and are omitted from the actionable list unless an authoritative AP-originated probe response exposes the SSID for the matching BSSID.
- Client probe requests are not treated as authoritative AP identity evidence.
- Recently absent groups may remain visible according to the persisted **LIST AGE** and **LIST DIST** presentation-retention settings. A BSSID is considered currently observed only when it appeared in the latest completed scan; retained-but-absent rows display **RECENT** instead of presenting stale RSSI as current.
- The scrollbar remains visible for layout consistency and becomes inert when the list fits on one page.

The current default presentation-retention limits are 90 seconds and 150 meters when usable current/last-observation GPS data exists. These settings affect UI retention only; they do not redefine observation truth, characterization scheduling, or connectivity selection.

## Network detail

Selecting a grouped SSID/security row opens a network detail view. The top of the screen shows the representative group status, SSID, security type, and BSSID count. The middle of the screen enumerates each retained BSSID in the group with its own:

- a green/yellow check or red X matching the BSSID characterization result;
- full BSSID;
- current RSSI, or `REC` when retained but not currently observed;
- channel;
- IEEE manufacturer (including local/randomized and unknown fallbacks); and
- characterization activity such as `JOIN`, `HTTPS`, `Q`, a signal gate such as `< -80`, or `DONE` when that BSSID already has a successful green/yellow result and no work is pending.

The per-BSSID list is scrollable when more than three radios are retained. Tapping a BSSID opens a second, scrollable detail view for that radio. The BSSID detail exposes the retained characterization evidence, including client IP, netmask, gateway, DNS servers, public IP, Cloudflare colo, and the retained successful-characterization location centroid when available. Touch swipes and trackball up/down both provide vertical scrolling on Live lists/detail views.

**RECHECK** lives on the BSSID detail screen and explicitly targets that BSSID. It is available only while that radio is currently observed and eligible. Credential actions remain on the grouped network detail because credentials belong to the SSID/security profile shared by the group.

Grouping remains presentation-only: the characterization service continues to own independent BSSID-specific observation sessions, status, retries, and evidence.

## Credentials

A secured observed network without a matching profile can open the credential editor. Password entry uses the T-Deck keyboard. Profiles are stored in internal LittleFS through `profile_service` and contain a stable profile ID, SSID, security mode, user-added flag, and up to four credentials with stable credential IDs.

Adding a credential deduplicates an identical saved password and otherwise appends it without replacing earlier credentials. After saving, Hotspotter explicitly tests that exact credential against the selected BSSID. The credential view lists the saved credentials for the logical SSID/security profile; tapping one explicitly tests that credential. A `*` marks the credential currently known to have worked for the representative BSSID.

Successful BSSID characterization retains only the stable credential ID as evidence in SD history. The password remains profile-owned secret material in internal LittleFS. Automatic characterization prefers the BSSID's known-good credential when one is available and otherwise uses the first saved credential; it does not cycle automatically through every saved credential.

For supported personal WPA-family networks, **TRY SSID** is an explicit user action that treats the currently observed SSID as a transient passphrase candidate. It is offered only when the SSID length is valid for a WPA passphrase. The candidate is not stored before testing; once association/DHCP succeeds it is deduplicated/appended to the profile and becomes the BSSID's known-good credential. A failed attempt leaves persistent profile state unchanged.

The current profile service is bounded to 32 profiles and four credentials per profile. Profile passwords are serialized as plaintext JSON inside the internal LittleFS record (flash encryption is not enabled by this project baseline), and the credential-view screen displays stored passwords on the device. Credentials themselves are not written into the SD characterization journal or normal logs.

## Current limitations

- Dedicated captive-portal classification and richer probe evidence are not implemented.
- Profile management/forget UI is not implemented.
