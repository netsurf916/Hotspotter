# Capture

Capture is the dashboard and settings of Hotspotter's background packet capture, the third view in the dock. The capture pipeline and its file format are defined in [Architecture](../ARCHITECTURE.md#packet-capture); uploading the segments is described in [Sync](SYNC.md). Future capture work belongs in [Roadmap](../ROADMAP.md).

## What is recorded

While capture is on, every 802.11 management, data and control frame the radio hears during passive scans is written to the SD card as PCAPNG: Radiotap headers with channel, signal and noise, and a Kismet GPS option with the position when GPS tagging is on and a fix is no older than 3 s. Frames longer than 2400 bytes are truncated and keep their original length. The files are `/sdcard/captures/drive-NNNNNNNN.pcapng`, the same layout RFScout Wardriving writes, and RFScoutWeb imports them.

Capture rides the scan: it hears each channel the scan visits for 200 ms in turn. It sends nothing. It records only while it has a valid clock, because packet times are anchored to UTC.

Capture is on by default.

## Dashboard

<img src="../assets/screens/capture.png" width="320" align="right" alt="Capture dashboard: PAUSED At Home with the switch on, tiles 0 frames/s, 51 saved, 0 dropped, segment #15, and the frames-per-second chart" title="The Capture dashboard, paused at Home">

- **State.** A pill and a reason, with a switch that turns capture on or off:
  - **REC**: recording; the line shows the channel of the latest frame;
  - **PAUSED**: **Radio joined to a network** (a check, an upload or a firmware update holds the station), or **At Home** (a Home is present and **Pause at Home** is on). The open segment stays open across a pause;
  - **WAITING**: **No SD card**, or **Waiting for GPS or network time**;
  - **ERROR**: **Card write failed; retrying**, retried after 30 s;
  - **OFF**: turned off.
- **Tiles.** Frames per second (frames heard in the last second, including dropped ones), frames saved, frames dropped, and the open segment number.
- **FRAMES PER SECOND • 60 s.** A line chart of the last minute.
- **CHANNEL ACTIVITY 1 - 14.** Bars of the frames heard per channel over the last minute, scaled to the busiest channel. Channels the scan does not visit stay empty.
- **Frame mix.** The share of management, data and control frames since start.
- **Storage.** Segments on the card and their total size, the open segment's size against the segment limit, and how many segments are kept.

The status bar shows an eye icon while capture is on: blinking red while recording, dim while paused or waiting, orange on an error.

## Settings

<img src="../assets/screens/capture-settings.png" width="320" align="right" alt="Capture settings: Segment size 16 MB, Keep segments 64, At most 1.0 GB of captures, and the GPS tags switch" title="Capture settings">

**Capture settings** opens a page with:

- **Segment size**: 4, 8, 16 (default), 32, 64 or 128 MB. Applies from the next segment.
- **Keep segments**: 4, 8, 16, 32, 64 (default), 128 or 256. A line below shows the resulting maximum size of all captures (segment size times segments kept).
- **GPS tags**: attach the position to frames with a fresh fix (default on).
- **Pause at Home**: do not record while a Home network is present (default on).
- **Close segment now**: close the open segment so it can be uploaded; recording continues in a new one.
- **Delete all captures**: after a confirmation page, delete every capture segment on the card, including any not yet uploaded. Recording continues in a fresh segment.

Before a new segment opens, the oldest segments are deleted until fewer than **Keep segments** remain and the card has room for one more segment plus 64 MiB. Settings persist in internal flash.

## Dropped frames

The radio callback copies each frame into one of 96 preallocated slots and never waits. A frame is counted as dropped when no slot is free, when the writer has no open segment (for example while it waits for room), or when a write fails. A sustained drop count means the SD card cannot keep up with the frame rate.

## Current limitations

- Retention deletes the oldest segments whether or not they were uploaded.
- Capture follows the passive scan; there is no mode that stays on one channel.
- Capture is Wi-Fi only; Bluetooth is not recorded.
- The settings note says capture pauses to check a network or upload; it also pauses while a firmware update holds the radio.
- After the card is removed, capture stays in **WAITING** until the device restarts.
