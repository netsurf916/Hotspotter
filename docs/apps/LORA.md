# LoRa

LoRa is Hotspotter's passive 915 MHz LoRa scanner, the fourth view in the dock. It uses the T-Deck Plus's SX1262 radio (US 902-928 MHz band) as a receiver only: **it never transmits**. The service is described in [Architecture](../ARCHITECTURE.md#lora-scanner). Future LoRa work belongs in [Roadmap](../ROADMAP.md).

## What it hears

The radio listens to one target at a time. A target is a frequency, spreading factor, bandwidth, coding rate and sync word, chosen by the **Listen to** setting:

| Plan | Frequency | Modulation | Notes |
| --- | --- | --- | --- |
| Meshtastic **LongFast** (default) | 906.875 MHz | SF11, 250 kHz, CR 4/5 | The default channel most Meshtastic meshes use in the US |
| Meshtastic LongSlow | 905.3125 MHz | SF12, 125 kHz, CR 4/8 | |
| Meshtastic MediumSlow | 914.875 MHz | SF10, 250 kHz | |
| Meshtastic MediumFast | 913.125 MHz | SF9, 250 kHz | |
| Meshtastic ShortSlow | 920.625 MHz | SF8, 250 kHz | |
| Meshtastic ShortFast | 918.875 MHz | SF7, 250 kHz | |
| LoRaWAN uplinks | 903.9-905.3 MHz | SF7-SF10, 125 kHz | US915 sub-band 2 (channels 8-15): each channel and SF for 0.4 s in turn |
| Survey (rotate all) | all of the above | | LongFast for 40 s, the other presets for 12 s each, then one LoRaWAN sweep |

Each Meshtastic frequency is the slot Meshtastic itself picks for a preset's default channel. A mesh that sets its own channel name or frequency slot is not heard. A LoRaWAN uplink is short, so the sweep catches only some of them. Meshtastic nodes rebroadcast each other's packets, so one message often arrives more than once: a packet with the same sender and packet id as one heard in the last 10 minutes is a **repeat** and is ignored (not counted, listed or journaled). RFScoutWeb applies the same rule to what it receives. Hotspotter stays on a target while a packet is arriving, for at most 1.5 s.

### What is decoded

- **Meshtastic.** Every packet's 16-byte header is unencrypted: sender and destination node numbers, packet id, hop limit and hop start (so hops away), and the channel hash. Hotspotter decrypts only packets on the preset's **public default channel** (key `AQ==`, channel hash 8 for LongFast). From those it reads the port, plus:
  - node names and hardware from NODEINFO;
  - the self-reported position from POSITION;
  - battery, voltage, channel utilization and airtime from TELEMETRY device metrics;
  - temperature, humidity and pressure from environment metrics.

  Packets on other channels, and direct messages, are counted as **encrypted**. **Text message contents are never stored or shown**; the journal keeps only their length.
- **LoRaWAN.** The message type and DevAddr, frame counter and port of a data uplink, or the JoinEUI, DevEUI and DevNonce of a join request. Payloads are encrypted end to end and are not read.

## Dashboard

<img src="../assets/screens/lora.png" width="320" align="right" alt="LoRa dashboard: LISTEN on LongFast 906.875 SF11 with the switch on, tiles 7 packets, 4 nodes, 4 decoded, -97 noise dBm, and the packets-per-minute chart" title="The LoRa dashboard">

- **State.** A pill, what the radio is tuned to, and a switch that turns the radio on or off:
  - **LISTEN**: receiving; the line shows the target, its frequency and spreading factor;
  - **STARTING**: the radio is being set up after boot;
  - **NO RADIO**: the SX1262 did not answer at boot;
  - **ERROR**: radio commands failed; retried every 10 s;
  - **OFF**: turned off (the radio sleeps).
- **Tiles.** Good packets since boot, nodes in the list, Meshtastic packets opened with the default key, and the channel noise floor in dBm (sampled once a second between packets).
- **PACKETS PER MINUTE • 60 min.** A bar chart of the last hour.

Below the **LoRa settings** button is the node list, most recently heard first (up to 48 shown, 256 kept):

<img src="../assets/screens/lora-nodes.png" width="320" align="right" alt="LoRa node list: a LoRaWAN join DevEUI, a LoRaWAN DevAddr, Test Relay Hill (Heltec V3, 1 hop, 12 km E) and an encrypted node" title="Heard nodes (test packets)">

- a **green** dot: a Meshtastic node with at least one opened packet. The title is its long name, and the line shows its hardware, hops (**direct** when heard without a relay), packet count and age;
- a **blue** dot: a Meshtastic node heard only on a private channel (**encrypted**), titled by node number `!a1b2c3d4`;
- a **purple** dot: a LoRaWAN device, by DevAddr, or by DevEUI when only a join was heard.

The right side shows the latest RSSI, and the distance and direction to the node's self-reported position when both it and a GPS fix exist.

## Node page

<img src="../assets/screens/lora-node.png" width="320" align="right" alt="Node page for Test Relay Hill: node !a1b2c3d4, Heltec V3 TRH, Router, 1 hop, -85 dBm SNR 4.5, 4 packets" title="A Meshtastic node (test packets)">

Selecting a node opens its page.
- Every node shows signal (RSSI and SNR) and the best RSSI, packets (and how many were opened), first and last heard, and the target it was heard on.
- Meshtastic nodes also show:
  - name, node number, hardware and short name, role, hops away and last port;
  - **REPORTED POSITION**: position, distance and direction from here, and altitude;
  - **TELEMETRY**: battery and voltage (**Powered** above 100%), channel utilization and transmit airtime, and sensors.
- LoRaWAN devices show their frame counter and port.

A dash means the node has not broadcast that information.

## Settings

<img src="../assets/screens/lora-settings.png" width="320" align="right" alt="LoRa settings: Listen switch on, Listen to LongFast, and the plan description" title="LoRa settings">

**LoRa settings** opens a page with:

- **Listen**: turn the radio on or off (default on).
- **Listen to**: the plan from the table above (default LongFast), with a description below.
- **Keep on SD card**: journal every packet (default on).
- **Recent packets**: the last 32 packets with age, sender, port or type, RSSI/SNR and size.
- **Band scan**: see below.
- **Clear node list**: forget heard nodes. The SD journal is kept.

## Band scan

<img src="../assets/screens/lora-band.png" width="320" align="right" alt="Band scan: bars of noise per 250 kHz across 902-928 MHz, peak 909.875 MHz at -73 dBm, average -90 dBm" title="Band scan">

**Band scan** steps the radio across the whole band in 104 slots of 250 kHz and shows the strongest of four instantaneous RSSI samples per slot, from a -130 dBm floor. Below it are the peak slot and the average. Listening pauses for about a second during a scan. A single tall bar is usually a burst that happened to be on the air. A peak that stays put is a busy channel or local interference. **Scan again** repeats it.

## Journal

With **Keep on SD card** on, every packet is appended to `/sdcard/lora/lora-NNNNNNNN.jsonl`. Segments are 256 KiB, and the newest 64 are kept. Each line is one JSON object of type `lora_packet` with these fields:
- **Always:** the clock time, the observer's position when the GPS fix is no older than 5 s, frequency, SF, bandwidth, RSSI, SNR, length and target.
- **Meshtastic:** the header fields and, when opened, the port, position, names, telemetry or text length.
- **LoRaWAN:** the frame fields.
- **Neither:** the first 64 payload bytes in hex.

[Sync](SYNC.md) uploads these lines as `lora_packet` records (the **LoRa** source under **What to send**, on by default), and RFScoutWeb shows the heard nodes on its LoRa map layer. Turning **Keep on SD card** off means nothing is uploaded.

## Limitations

- One target at a time: while the radio listens to LongFast it cannot hear other presets or LoRaWAN.
- Only US 902-928 MHz frequencies are built in.
- LoRaWAN downlinks, Meshtastic channels other than the presets' defaults, and other LoRa systems with a different sync word are not heard.
- The node list lives in memory and starts empty after a restart.
