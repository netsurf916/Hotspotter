# System

System is Hotspotter's device-status and settings view, the last in the dock. Shared display, storage, GPS, power, persistence, and input contracts are defined in [Architecture](../ARCHITECTURE.md); future device UX belongs in [Roadmap](../ROADMAP.md).

## Status

<img src="../assets/screens/system.png" width="320" align="right" alt="System view scrolled to the GPS card (12 satellites, position, altitude, speed and the GPS clock) and the SD card panel (AES-256 encrypted, 9.5 MB of 28.8 GB used)" title="The System view: GPS and SD card">

The view shows:

- **Hotspotter** with the firmware version, uptime, and free internal RAM and PSRAM;
- **Battery**: percentage and measured voltage, with a bar (red at 15% or less, yellow at 30% or less);
- **GPS**: satellites and position, altitude and speed with a fix; **No fix (N)** when the receiver is present without a position; **Absent** when no NMEA arrives. Below it, the clock in UTC and its source (**GPS**, **network**, **manual** or **not set**);
- **SD card**: **AES-256 encrypted** with used and total space and a bar, or **No card** with the storage state, such as **No card detected**, **Card removed or failed; reinsert and restart**, **Card formatted by newer firmware or unsupported**, **Card header unreadable; retrying** or **Card key record unusable**.

Below the cards, one button per page: **Firmware updates**, **Saved passwords**, **Checking & history**, **Display & lists**, **Calibrate touch** and **Erase SD card**. A hint at the bottom recalls the input shortcuts.

## Status bar

The status bar above every view and page shows the local time (`--:--` before the clock is set), the title of the open page or view, and icons:

| Icon | Shown |
| --- | --- |
| **LOCK** (yellow) | The input lock is on |
| Home | A Home is present (purple; yellow while an upload waits for the battery) |
| Upload arrow | An upload run is active (blinking blue; yellow while waiting to retry) |
| Eye | Capture is on (blinking red while recording; dim while paused or waiting; orange on an error) |
| GPS | Green with the satellite count when there is a fix; yellow when the receiver has no fix; dim when absent |
| SD card | Green when an encrypted card is mounted; dim otherwise |
| Battery | Level and percentage (red at 15% or less, yellow at 30% or less) |

## Navigation and input lock

The input contract is in [Architecture](../ARCHITECTURE.md#ui-shell-and-input). In short: trackball up/down moves the focus (and scrolls the content once the focus cannot move further), left/right switches views (or adjusts a focused setting; on a page, left goes back), a click activates, and holding the trackball 0.8-2 s goes back. Keys `1`-`6` show a view, Backspace goes back outside text fields, and Enter or Space activates.

Holding the trackball center button for two seconds toggles the global input lock. A toast confirms it (**Input locked - hold trackball to unlock**, **Input unlocked**).

While locked:

- trackball navigation, keyboard input, and touch do not reach the UI;
- those physical inputs still count as user activity and can wake/reset display idle;
- waking the display with the center button consumes that press, so the button must be released and held again to unlock; and
- the lock is intentionally session-only and is not restored after reboot.

The hold that locks or unlocks the device is consumed and does not produce another UI action.

## Firmware updates

**Firmware updates** opens the update page; an available version is shown beside the button. See [Firmware updates](UPDATES.md).

## Saved passwords

<img src="../assets/screens/saved-passwords.png" width="320" align="right" alt="Saved passwords list: gateway-w WPA2, 2 APs; couscousorbi WPA2, 0 APs; AOEMGarminGuests WPA2, 0 APs" title="Saved passwords">

**Saved passwords** lists every saved password (at most 32) by network name, numbered `SSID #2` when several share a name, with its minimum security and the number of access points it has joined (`WPA2 • 2 APs`). With none it reads **No saved passwords. Open a network in Nearby and tap Add password.**

<img src="../assets/screens/saved-password.png" width="320" align="right" alt="A saved password's page for gateway-w: WPA2 or stronger, 2 learned access points, a masked password, the learned BSSIDs, and Show, Edit and Forget" title="One saved password">

Selecting one opens its page, titled with the network name: **Profile** (`SSID #N`, when numbered), **Security** (**WPA2 or stronger**), **Access points** (`N learned`), **Password** (masked as `*`) and the learned BSSIDs, oldest first. Three buttons:

- **Show** toggles the password between masked and plain text;
- **Edit** opens the password editor; the learned access points are kept (**Password changed**). An empty password is not saved (**Empty password not saved; use Forget**). Unlike editing from Nearby, no check is started;
- **Forget** deletes the password at once (**Password forgotten**); the page and the list behind it close.

The list closes itself when the saved passwords change while it is open, for example after **Edit**, or when a check teaches a password a new access point; open it again to see the change. How passwords are chosen and learn access points is described in [Nearby](NEARBY.md#passwords) and [Characterization policy](../CHARACTERIZATION.md#saved-passwords).

## Checking & history

<img src="../assets/screens/checking.png" width="320" align="right" alt="Checking & history page: Auto check on, Match distance 100 m, and the note on when a saved password is tried" title="Checking & history">

**Checking & history** holds the characterization settings, persisted by the characterization service in the internal store:

- **Auto check** (default on): join eligible networks by themselves at -80 dBm or better. Off, only **Check**, **Recheck this access point** and **Try** start a check;
- **Match distance** (Off, 50, 100 (default), 200 or 500 m): a saved password that has not joined this access point is still tried on it when you are this close to where one of the access points it joined was recorded. Off leaves only access points heard nearby as evidence. See [Characterization policy](../CHARACTERIZATION.md#saved-passwords).

**HOTSPOTS HISTORY** shows the journal state: **History unavailable: no SD card**, **Loading history N%**, or the number of identities and the journal size, with **bad lines skipped** when malformed lines were found and **writes pending** while results wait for the card. **Compact history** rewrites the journal as one summary per identity in the background (**Compacting history**); it is enabled once the history is loaded and no malformed line was found, and otherwise answers **History cannot be compacted now**. Compaction also runs by itself after a load that read more than 1 MiB. See [Architecture](../ARCHITECTURE.md#persistence-model).

## Display & lists

<img src="../assets/screens/display.png" width="320" align="right" alt="Display & lists page: under DISPLAY, Brightness 40%, Dim after 15s and Screen off 30s steppers with arrow buttons; NEARBY LIST below" title="Display & lists">

**Display & lists** opens a page of steppers in two groups, **DISPLAY** and **NEARBY LIST**; trackball left/right, the `<` and `>` buttons, or Enter (one step up) change the focused one:

- **Brightness**: 10-100% in steps of 10 (default 100%);
- **Dim after**: Never, 15 s, 30 s, 1, 2 or 5 min (default 1 min);
- **Screen off**: Never, 30 s, 1, 2, 5 or 10 min (default 2 min). Dimming must come before screen-off; a step that breaks that order is ignored;
- **Keep unseen**: how long a network no longer heard stays in the Nearby list: 30 s, 1 min, 90 s (default), 2, 5 or 10 min;
- **...within**: unless the device moved farther than 50, 100, 150 (default), 250, 500 or 1000 m from where it was last heard.

Display policy is owned and persisted by `display_idle`. Nearby-list retention is UI-owned and persisted separately through the internal persistent store. Retention controls only how long a recently absent network may remain in presentation; it does not make a BSSID currently observed and does not authorize characterization or connectivity use.

## Calibrate touch

**Calibrate touch** reruns the same five-point calibration used when no valid stored calibration is available. The new calibration replaces the persisted touch calibration after it passes geometry validation. While a characterization is in progress the button only shows **Wait for the current check to finish**, so calibration cannot pause an in-flight check.

## Erase SD card

**Erase SD card** opens a confirmation page. **Erase and re-key** destroys everything on the card (verified hotspots, captures, tracks and logs not yet uploaded, and the upload progress), formats it with a new encryption key, and restarts the device. Saved passwords and settings stay on the device. The card's data cannot be recovered afterwards, by this device or any other.

The card is encrypted with keys kept in this device's internal flash, so it cannot be read in a PC. Inserting a card that this device did not format, including another Hotspotter's card or a camera card, erases and formats it without asking; a plaintext Hotspotter card keeps only its characterization history. See [Encrypted SD card](../ARCHITECTURE.md#encrypted-sd-card).

## Current limitations

- System does not provide diagnostic/event-history presentation.
- Opening **Saved passwords** again after the saved passwords changed closes the list at once; a second tap opens it.
- **Show** keeps its label while the password is shown.
- After the card is removed or fails, it is not mounted again until the device restarts.
- **Keep unseen** shows the 90 s option as **1m**.
- **Calibrate touch** is not blocked while an upload or firmware update holds the radio.
