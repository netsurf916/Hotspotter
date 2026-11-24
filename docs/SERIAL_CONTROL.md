# Serial control

Serial control lets a host inspect and drive a connected Hotspotter over USB: switch views, tap the screen, press trackball and keyboard keys, capture the screen, save a password, check a network, change the checking settings, inspect or compact the history, run an upload, and set up or simulate a Home. It is how the device is tested without touching it, and how a field problem is checked once the device is back on the desk.

Firmware built with `CONFIG_HOTSPOTTER_SERIAL_CONTROL` (menu **Hotspotter**, on by default) accepts line commands on the same USB Serial/JTAG port that `idf.py monitor` uses. Anyone with the USB cable can already flash the device, so it adds no remote access. How it is built is in [Architecture](ARCHITECTURE.md#serial-control).

## Connecting

The T-Deck Plus shows up as one USB serial device, for example `COM5` on Windows or `/dev/ttyACM0` on Linux. The baud rate is ignored by USB Serial/JTAG; the tools use 115200. Leave DTR and RTS deasserted: on USB Serial/JTAG they reset or strap the chip. `idf.py monitor` and `tools/serial_control.py` both handle that.

A change of those lines between programs resets the board (`status` then shows `reset=11`, a USB reset). Opening the port with both lines deasserted, as `tools/serial_control.py` does, does not reset it, so consecutive runs of the script keep the device running. Expect one reset on the first open after flashing, after a program that leaves the lines asserted, or after a run that was killed before it closed the port (for example by piping it into `grep -q`, which exits at its first match). Since each reset starts again at Nearby, run a navigation sequence and its `screen` captures in one invocation.

Type a command in `idf.py -p COM5 monitor` and press Enter, or script a sequence:

```sh
python tools/serial_control.py --port COM5 status heap
python tools/serial_control.py --port COM5 --grep "hs>|upload:|home:" \
    "home list" "upload start" sleep:60 "upload status"
```

The script needs pyserial, which the ESP-IDF Python environment includes. It sends each command, prints what comes back, and moves on once the reply ends with `hs> ok`, or after `--wait` seconds (default 3) of silence. `screen` waits at least 15 s.

- `sleep:N` sends nothing and listens for N seconds, for example while a check or an upload runs.
- `--grep "a|b"` prints only reply lines and lines that contain one of the `|`-separated plain texts (not a regular expression).
- `--screenshot PATH` names the PNG that `screen` writes (default `screen.png`). Later captures in the same run are numbered: `shot.png`, `shot-1.png`, `shot-2.png`.
- `--scale N` enlarges each capture N times.
- Output is only seen while the script runs; anything the device logs between two runs is lost.

## Replies

Every reply line starts with `hs> `, and each command ends with `hs> ok`, even one that failed; an unknown word answers `unknown command '…'; try help`. Ordinary log lines, such as `I (12345) home: Home "HomeNet" present`, are interleaved with replies, and a long log line can run into a reply on the same line.

A command line is at most 159 characters; a longer line is discarded whole rather than run as a prefix. Words are split on spaces and tabs, at most 8 per line; later words are dropped. Up to 6 lines can wait for the main task; a seventh is dropped with a `command dropped` warning. Commands that take an SSID join the remaining words with single spaces, so `check My Network` works, though runs of spaces count as one.

## Commands

### Device and screen

| Command | Does |
| --- | --- |
| `help` | List every registered command with its usage |
| `status` | Four lines: firmware version, uptime, reset reason (`esp_reset_reason_t`), view, top page title, page depth, input lock and display state; Wi-Fi state, joined SSID, connectivity client and state, retained AP count, characterization busy; SD, encryption, clock, GPS, fix, satellites, battery; capture state and frames saved, upload state and message, present Home and its text |
| `heap` | Free and largest blocks of internal, DMA-capable and PSRAM memory, and the lowest internal free since boot |
| `release-key` | The fingerprint (SHA-256 of the DER public key) of the release key this firmware requires OTA builds to be signed with |
| `view [name\|1-6]` | Without an argument, list the views with their numbers (`*` marks the visible one). With one, show that view (`view sync`, `view 5`) and close any open pages |
| `back` | Close the top page; replies `depth=N`, read before the page has closed, so it still counts that page (`status` shows the new depth). Unlike the Back key it does not leave a view for Nearby |
| `tap <x> <y> [ms]` | Touch the screen at a point for `ms` (default 80, at least 40). Replies `busy` while an earlier tap or swipe still runs, or while the input lock is on |
| `swipe <x0> <y0> <x1> <y1> [ms]` | Drag from one point to another over `ms` (default 300) |
| `key <name> [count]` | Inject a trackball or special key, as if pressed: `up`, `down`, `left`, `right`, `select`, `long`, `back`, `enter`, `backspace`, `space`. At most 16 repeats per command; the input queue holds 63 events. Replies `sent=N`, the number queued |
| `type <text>` | Type characters as if from the keyboard; words are joined with one space. Up to 63 characters fit the input queue; replies `typed=N`, the number queued. Split longer text over several commands |
| `screen` | Dump the display framebuffer (see [Screen capture](#screen-capture)) |
| `display [brightness <pct>] [dim <s>] [off <s>]` | Show or set the display brightness and the dim and screen-off timeouts (0 = never), as System > Display & lists does |
| `reboot` | Restart the device |

What each key does depends on the focused widget; the input contract is in [Architecture](ARCHITECTURE.md#ui-shell-and-input). In short: `up`/`down` move the focus, `select` and `enter` activate it, `left`/`right` adjust a stepper or switch views, and `long` and `back` go back.

Screen coordinates are the logical 320x240 frame. The status bar is the top 22 pixels and the dock the bottom 40; the dock buttons are centred at x = 32, 96, 160, 224 and 288, y = 220.

```text
>>> status
hs> version=0.4.0 uptime_s=943 reset=1 view=Nearby page="Nearby" depth=0 locked=0 display=0
hs> wifi=1 ssid="" conn_client=0 conn_state=0 aps=23 busy=0
hs> sd=1 encrypted=1 time=1 gps=1 fix=1 sats=9 battery=87%
hs> capture=2 "" saved=48211 upload=0 "Ready" home=-1 "Away"
hs> ok
```

The numbers are:

- `display`: 0 on, 1 dimmed, 2 off.
- `wifi`: 0 idle, 1 scanning, 2 connecting, 3 connected, 4 failed.
- `conn_client`: 0 none, 1 characterization, 2 firmware update, 3 upload. `conn_state`: 0 idle, 1 selecting, 2 connecting, 3 connected, 4 no candidate, 5 failed.
- `capture`: 0 off, 1 waiting, 2 recording, 3 paused, 4 error.
- `upload`: 0 idle, 1 connecting, 2 enrolling, 3 sending, 4 done, 5 failed, 6 waiting to retry.
- `home`: index of the present Home, or -1.

### SD card

The card is encrypted, so these commands are the way to read it from a host. See [Encrypted SD card](ARCHITECTURE.md#encrypted-sd-card).

| Command | Does |
| --- | --- |
| `sd` | Encryption flag, total and free bytes |
| `sd ls [dir]` | Every file and directory on the card, or below `dir` (`sd ls captures`), three levels deep: type, size and path |
| `sd cat <path> [offset] [bytes]` | Up to 1024 bytes of a file as text lines, unprintable bytes escaped as `\xNN`. A negative offset counts from the end (`sd cat logs/hotspotter-03.log -1024`) |
| `sd hex <path> [offset] [bytes]` | Up to 4096 bytes (default 256) as `hs> x <offset> <hex>` lines of 32 bytes, for `tools/pcapng_check.py` |

### Networks

| Command | Does |
| --- | --- |
| `aps` | Up to 40 currently observed access points, best status and then strongest first: BSSID, RSSI, channel (`ch6`), security, `status` (0 red, 1 yellow, 2 green), `checked` (1 when characterized), `eligible`, `activity` (0 none, 1 signal gate, 2 queued, 3 joining, 4 HTTPS check, 5 paused, 6 network time, 7 gateway hint, 8 history loading) and SSID; then the count |
| `cred <password\|-> <ssid>` | Save a password for that SSID, or forget one with `-`. The security mode is taken from the first retained AP with that SSID. Saving updates the only compatible saved password, or adds a new one when there are none or several; `-` forgets the first compatible one. After saving, a manual check of that AP is requested |
| `check <ssid>` | Ask for a manual check of the strongest currently observed AP of that SSID; replies with the request result or `not in range` |
| `profiles` | One `profile id=… ssid=… min=… bssids=N` line per saved password (minimum security and learned BSSID count; never the password), then one `ap … cred=… profile=… last=…` line per currently observed secured AP: its credential state, the profile it would use (`-` for none) and its last attempt |
| `checking [auto on\|off] [match <m>]` | Show or set **Auto check** and **Match distance** in metres (0 is off; any value up to 2000, while the System page steps through 50, 100, 200 and 500). Replies with the result of a change, then `auto=`, `match_m=` and `busy=` (a check in flight) |
| `history [compact]` | One line: journal `state` (`closed`, `replaying`, `ready`, `compacting`), `ready`, replay `percent`, malformed lines `bad` and `legacy_bad`, interrupted lines `torn`, `identities`, journal `bytes` and `segments`, records `pending`, `write_failed` and `migrating` (the single-file journal awaits migration). `history compact` starts a compaction, or names why it cannot (`ESP_ERR_INVALID_STATE` while loading or after malformed lines) |

### Capture

| Command | Does |
| --- | --- |
| `capture` | Two lines: state, reason, frames seen, saved and dropped, frames in the last second, channel of the latest frame; open segment number and bytes, segment count and total bytes, and the management/data/control counts |
| `capture on\|off` | Turn background capture on or off, as the Capture view's switch does |
| `capture rotate` | Close the open segment so it can be uploaded; recording continues in a new one. `ESP_ERR_INVALID_STATE` when no segment is open |

### LoRa

| Command | Does |
| --- | --- |
| `lora` | Two lines: state (`off`, `starting`, `listening`, `no_radio`, `error`), plan number and name, journal on or off, the target with its frequency, SF and bandwidth, and the noise floor; then packets, decoded, CRC/header errors, repeats (Meshtastic messages heard again and ignored), dropped, journal lines written and nodes |
| `lora on\|off` | Turn the radio on or off, as the LoRa view's switch does |
| `lora plan <n>` | Listen plan: `0` LongFast, `1` LongSlow, `2` MediumSlow, `3` MediumFast, `4` ShortSlow, `5` ShortFast, `6` LoRaWAN uplinks, `7` Survey |
| `lora journal on\|off` | **Keep on SD card** |
| `lora nodes` | Up to 24 nodes, newest first: id, names, hardware model, hops (`-1` unknown), RSSI, SNR, packets, age and whether a position is known |
| `lora recent` | The last 12 packets: target, sender, port or LoRaWAN message type (`encrypted` when not opened, `raw` when not decodable), RSSI, SNR, length, hops and age |
| `lora sweep` | Run a band scan (about a second) and print the dBm of the 104 slots of 250 kHz, 13 per line, each line starting with its first frequency in MHz |
| `lora clear` | **Clear node list** |
| `lora wipe` | Delete every journal segment in `/sdcard/lora` |
| `lora inject [wan] <hex>` | Test aid: process a payload as if heard on LongFast (or, with `wan`, a LoRaWAN uplink) at -85 dBm. Injected packets update the node list but are never journaled |

### Upload

| Command | Does |
| --- | --- |
| `upload` or `upload status` | One line: state, enrollment, last HTTP status, the source being sent, records sent and new to the server, captures sent of found, attempt of 8, and the message the Sync view shows |
| `upload start` | **Upload now**: a manual run over the best verified network in range |
| `upload stop` | Stop the run, including one waiting to retry |
| `upload sources [name on\|off]` | List each source as on or off, or set one: `hotspots` (or `history`), `sightings`, `track`, `captures`, `probes`, `logs` |
| `upload endpoint [url]` | Show the RFScoutWeb endpoint, or set it (`https://` only; a trailing `/` is added). Refused while a run is active |
| `upload id` | Device ID and token fingerprint, to compare with the pending entry on the server |
| `upload preview <source> [count]` | Print the records the first 1-10 lines (default 3) of a record source (`hotspots`, `sightings`, `track`, `lora`, `probes` or `logs`) would become, without the network and without moving any cursor. For `probes`, the first reports by name. Long records continue on lines that start with `+` |

```text
>>> upload status
hs> upload state=done enrollment=Approved http=200 phase=- sent=412 accepted=412 files=3/3 attempt=1/8 message="Done: 412 records, 3 captures"
hs> ok
```

See [Sync](apps/SYNC.md) for what each state means.

### Home

| Command | Does |
| --- | --- |
| `home` or `home list` | One `home id=…` line per Home (SSID, security code, BSSID count, whether gateway/subnet, gateway MAC and location are known, `(present)`), then `present`, `index`, `seen_s` (seconds since the present Home was last heard), `uploaded` (this visit's automatic run succeeded), `started` (this visit's run was started), `auto`, `floor`, `battery_wait` and the Home text |
| `home add <ssid>` | Make the network of that retained SSID a Home, or refresh the Home it belongs to, as **Set Home** does. Unlike the button it does not require a saved password |
| `home remove <id>` | Remove a Home |
| `home auto on\|off` | Upload at Home. Any word but `on` turns it off |
| `home floor <percent>` | Battery floor for automatic uploads, 0 (off) to 90 |
| `home away <seconds>` | Ignore every Home for that long, as if the device had driven off. The present Home counts as left at the next one-second poll |

A list with only the summary line has no Home stored, so nothing can be detected. Check that first when an automatic upload never starts. A `seen_s` that keeps growing while the network is in range means the access point heard is neither listed nor confirmed by GPS. See [Home networks](apps/SYNC.md#home-networks).

## Screen capture

`screen` writes `hs> screen 320 240 rle565`, then lines that start with `S:` and carry base64 of run-length-encoded pixels as (count, low byte, high byte) RGB565 triplets, then `hs> screen end lines=N checksum=XXXXXXXX`. Every other log output is silenced while it runs, and log levels are set back to Info afterwards. It reads the logical framebuffer, so it works with the panel off and without the burn-in shift. `tools/serial_control.py` decodes the dump into a PNG.

## Recipes

**Take a screenshot of every view:**

```sh
python tools/serial_control.py --port COM5 --screenshot tour.png --scale 2 \
    "view 1" sleep:1 screen "view 2" sleep:1 screen "view 3" sleep:1 screen \
    "view 4" sleep:1 screen "view 5" sleep:1 screen
```

This writes `tour.png` and `tour-1.png` to `tour-4.png`. Open a page first with `key select` or `tap`, and `back` returns from it.

**Add a password and check a network:**

```sh
python tools/serial_control.py --port COM5 --grep "hs>|characterization" \
    "cred correct-horse HomeNet" sleep:30 aps profiles
```

The network must already be in the retained list. `cred` saves the password and requests a check of the first retained AP of that name; `check HomeNet` checks the strongest one instead. The check joins, waits for DHCP, queries NTP and runs the HTTPS request; the AP's line then shows `status=2` (green) or `status=1` (yellow), and the attempt's outcome is logged. `profiles` shows that the password learned the AP (`cred=Known`). `cred - HomeNet` forgets the password again.

**Turn automatic checks off and see the history:**

```sh
python tools/serial_control.py --port COM5 "checking auto off match 200" history "history compact"
```

**Mark the network you are at as Home:**

```sh
python tools/serial_control.py --port COM5 "home add HomeNet" "home auto on" "home list"
```

Marking the network you are at counts as this visit's arrival: with **Upload at Home** on, the automatic upload starts within a second.

**Simulate a trip home.** A Home counts as left 90 s after its last sighting, and coming back within five minutes of leaving is the same visit, so stay away a little over 300 s for a fresh arrival:

```sh
python tools/serial_control.py --port COM5 --grep "hs>|home:|upload:" \
    "home away 320" sleep:340 "home list" "upload status"
```

Expect `Home "HomeNet" left`, then after the pause `Home "HomeNet" present`, `Home arrival: automatic upload ESP_OK`, the join and the upload, and `home list` with `started=1`. An automatic run that was still active when the Home was left is stopped.

**Run an upload:**

```sh
python tools/serial_control.py --port COM5 --grep "hs>|upload:" \
    "upload endpoint https://example.net/rfscout/" "upload id" "upload start" sleep:30 "upload status"
```

A first run ends with `Waiting for approval - fingerprint xxxx-xxxx-xxxx-xxxx`. Approve the device on the server after comparing that fingerprint with `upload id`, then run `upload start` again. `upload preview hotspots` shows what the history records will look like before anything is sent, and `upload preview probes` the gateway probe reports.

**Inspect captures:**

```sh
python tools/serial_control.py --port COM5 capture "sd ls captures" "capture rotate"
python tools/serial_control.py --port COM5 \
    "sd hex captures/drive-00000001.pcapng 0 4096" \
    "sd hex captures/drive-00000001.pcapng 4096 4096" | python tools/pcapng_check.py
```

`tools/pcapng_check.py` reassembles the `hs> x` lines (or reads a `.pcapng` file given as an argument), walks the blocks the way RFScoutWeb reads them and prints the section header, the interface link type (127, 802.11 with Radiotap), the first eight packets with their frequency, signal and GPS position, and the packet and GPS-tagged counts. A block cut off at the end of the dump is reported, not treated as an error. Each `sd hex` reads at most 4096 bytes, so a longer prefix needs more commands with increasing offsets.

## Behavior to know

- A key, tap or swipe sent while the display is dimmed or off wakes it and is then delivered, so injected input is never lost to a wake.
- Injected keys and typed characters are dropped while the input lock is on, as real ones are; `key` and `type` then report fewer queued. Injected taps and swipes are refused while the lock is on (`busy`).
- Views see injected input exactly as real presses. A key meant for one page lands on whatever page is open, so check `status` (`page=` and `depth=`) rather than assuming where a sequence ended.
- The keyboard shortcuts `1`-`6` switch views only when no page is open; typed into a text field they are text.
- `capture rotate` waits up to 3 s for the capture writer, and `upload stop` up to 1.5 s for the upload worker. The main loop, and with it the UI, waits too.
- `help` lists the commands this build registers; services add their own.

## Adding a command

A service registers commands when it starts, on the main task:

```c
static void ping_command( int a_argc, char *const a_argv[] )
{
    serial_control_reply( "pong %s", a_argc > 1 ? a_argv[ 1 ] : "" );
}

esp_err_t example_service_init( void )
{
#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
    (void)serial_control_register( "ping", "[text]: reply pong", ping_command );
#endif
    return ESP_OK;
}
```

Handlers run on the main task, from `serial_control_poll()`, so they follow the same rules as UI callbacks: they may call service APIs and must not block. Reply with `serial_control_reply()`, which adds the `hs> ` prefix; the framework prints `hs> ok` after the handler returns. Up to 48 commands can be registered. The core commands live in `main/serial_commands.c`; `capture`, `upload`, `home` and `history` are registered by their services. A new command belongs in the tables above.
