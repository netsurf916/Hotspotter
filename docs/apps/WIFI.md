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

- Named APs with the same SSID and advertised security mode are grouped into one row, unless characterization evidence shows they are different networks: BSSIDs that both have gateway/netmask or gateway MAC evidence and disagree are split into separate rows labelled `SSID #1`, `SSID #2`, … (numbered by size). Missing evidence never splits a row; an unevidenced BSSID joins the network whose evidence-bearing members it was last observed nearest to, or the largest network when no location is available. See [Architecture](../ARCHITECTURE.md#logical-network).
- The group representative prefers a currently observed BSSID, then stronger characterization status, then stronger RSSI.
- Hidden SSIDs remain internal and are omitted from the actionable list unless an authoritative AP-originated probe response exposes the SSID for the matching BSSID. Once exposed, that SSID is retained for the BSSID across later scans that report only the hidden beacon, until a different SSID or security mode is observed for it.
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

The per-BSSID list is scrollable when more than three radios are retained. Tapping a BSSID opens a second, scrollable detail view for that radio. The BSSID detail exposes the retained characterization evidence, including client IP, netmask, gateway, gateway MAC (when recorded), DNS servers, public IP, Cloudflare colo, and the retained successful-characterization location centroid when available. Touch swipes and trackball up/down both provide vertical scrolling on Live lists/detail views.

**RECHECK** lives on the BSSID detail screen and explicitly targets that BSSID. It is available only while that radio is currently observed and eligible. Credential actions remain on the grouped network detail because credentials belong to the SSID/security profile shared by the group; split `#N` networks with the same SSID/security share one profile.

Grouping remains presentation-only: the characterization service continues to own independent BSSID-specific observation sessions, status, retries, and evidence.

## Credentials

A secured observed network without a matching profile can open the credential editor. Password entry uses the T-Deck keyboard and is shown as entered rather than masked because stored credentials are already viewable on the device. When a matching profile already exists, the credential view provides an **EDIT** action that opens the editor pre-populated with the stored password so it can be corrected or replaced without first removing the profile. Saving updates the existing SSID/security profile and requests characterization again for the selected AP. If that BSSID is already being checked, the corrected credential is retained for one manual rerun after the in-flight attempt finishes.

Clearing the password while editing turns **SAVE** into **REMOVE**; saving an empty password deletes the SSID/security profile instead of storing a blank credential. The network detail then offers **ADD CREDS** again. Without a profile, secured APs in that group are no longer eligible: any queued or pending manual recheck is dropped, an attempt already in flight ends without recording a result, and no recheck is requested. Previously validated green/yellow results and SD history are kept. When adding credentials for a network that has no profile, **SAVE** stays disabled until a password is entered, so an empty profile is never created.

Profiles are stored in internal LittleFS through `profile_service` and currently contain a stable ID, SSID, security mode, password, and user-added flag. The current profile service is bounded to 32 profiles. Profile passwords are serialized as plaintext JSON inside the internal LittleFS record (flash encryption is not enabled by this project baseline), and the credential-view screen displays the stored password on the device. Credentials are not written into the SD characterization journal or normal logs.

## Current limitations

- Dedicated captive-portal classification and richer probe evidence are not implemented.
- There is no profile management list; a profile can be forgotten only from its network's credential editor while that network is retained in Live.
