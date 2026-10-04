# Multi-credential network profiles

Hotspotter supports a bounded set of credentials for one logical SSID/security profile so unrelated travel networks that reuse a generic SSID do not have to overwrite each other's passwords.

This behavior is intentionally conservative: automatic characterization does not cycle through a password collection, and **TRY SSID** is an explicit user action rather than background guessing.

## Motivation

Ordinary infrastructure Wi-Fi normally uses one credential across all BSSIDs in an ESS, so a single password per SSID/security pair works well. Travel environments create an ambiguity because unrelated organizations may reuse names such as `Guest`, `HotelWiFi`, or `FreeWiFi` while requiring different passwords.

Hotspotter already keeps characterization and history BSSID-specific. Multi-credential profiles use that per-radio evidence to remember which stored credential actually worked without making the secret itself BSSID-owned.

## Profile model

A profile continues to represent an SSID plus security mode and owns up to four credentials:

~~~text
network profile
  stable profile ID
  SSID
  security
  user-added flag
  credentials
    stable credential ID + password
    stable credential ID + password
    ...
~~~

Adding an identical password deduplicates to the existing credential. Adding a different password appends it while capacity remains.

The profile schema is version 2. Existing version-1 profiles migrate on load by preserving the stable profile ID and converting the old single password into the first credential.

Credential saves are transactional with respect to the in-memory profile set: if the persistent-store write fails, the attempted in-memory mutation is rolled back.

## BSSID credential evidence

A successful secured characterization may retain the stable credential ID that worked for that BSSID.

The association is evidence, not identity. If infrastructure is reconfigured, another credential can later become the known-good credential.

The SD JSONL history stores only the credential ID. Passwords remain inside the internal LittleFS profile record and are never copied into ordinary history or logs.

When choosing a credential:

1. Hotspotter prefers the BSSID's known-good credential when that ID still exists in the matching profile;
2. otherwise it uses the first saved credential; and
3. automatic characterization stops there rather than cycling through the remaining saved credentials.

Connectivity consumers such as Updates use the same BSSID preference, so a previously validated network is not accidentally rejoined with the wrong first credential.

## Explicit credential testing

The credential view lists saved credentials for the grouped SSID/security network. Tapping one explicitly requests characterization with that exact credential.

Adding a new credential also immediately targets the selected BSSID with that exact newly saved credential. A failed attempt does not replace an earlier known-good BSSID association.

The ordinary **RECHECK** path uses the BSSID's preferred credential when available and otherwise falls back to the profile's first credential.

## TRY SSID

For a currently observed personal WPA-family network, Hotspotter can expose **TRY SSID** when the SSID length is valid for a WPA passphrase.

The flow is explicit:

1. the user taps **TRY SSID**;
2. Hotspotter passes the SSID through the characterization/connectivity path as a transient password;
3. persistent profile state is not changed while the join is unresolved;
4. once the connectivity service reports a successful connected state, the candidate is deduplicated/appended to the profile and its stable credential ID becomes the BSSID's known-good credential; and
5. normal HTTPS characterization continues.

If the join fails, the transient candidate is cleared and persistent profile state is unchanged.

**TRY SSID** is not offered for open networks, WEP, enterprise/unsupported modes, hidden/unresolved SSIDs, or SSIDs too short to be valid WPA passphrases. Hotspotter does not automatically perform this experiment against observed secured networks.

## UI behavior

Credential management remains a logical-network concern:

- **CREDS** opens the saved credential set;
- **ADD** appends/deduplicates another password;
- tapping a saved credential tests that exact credential;
- **TRY SSID** performs the explicit transient experiment; and
- a `*` marks the credential currently known to have worked for the representative BSSID.

BSSID detail/history shows `CREDENTIAL: #N` when the retained credential ID maps to the current profile, or `CREDENTIAL: known` when history references an ID that is no longer locally resolvable. Plaintext passwords are not shown in BSSID history/detail.

## Boundaries

The implementation preserves Hotspotter's existing ownership boundaries:

- `profile_service` owns credential secrets and the LittleFS schema;
- characterization owns which credential is selected/tested and the BSSID success evidence;
- connectivity owns station association mechanics and only retains an explicit transient password for the lifetime of the characterization request;
- SD history may contain a credential ID but never the secret;
- SSID/security remains a useful logical grouping but is not treated as secure identity; and
- unknown secured networks remain passive-only unless the user supplies credentials or explicitly invokes **TRY SSID**.

## Questions to revisit after real-world use

Field use should inform whether the baseline needs further complexity:

- How often do identical SSID/security pairs actually require different passwords?
- Is BSSID-level known-good evidence sufficient, or would geographic/network evidence improve selection?
- Should automatic characterization ever fall through to alternate saved credentials, or should fallback remain explicit?
- Is four credentials per profile the right bound?
- How should individual stale credentials be removed once profile-management UI is implemented?
- Is **TRY SSID** useful often enough to retain as a dedicated action?
