#!/usr/bin/env python3
"""Drive a connected Hotspotter over its serial control.

Sends each command, prints the device's replies and log lines, and moves on once the reply
ends with "hs> ok" (or after --wait seconds of silence). A command of the form "sleep:N"
listens for N seconds without sending anything. "screen" captures the display; with
--screenshot the image is written as PNG (numbered when several are taken).

Examples:
    python tools/serial_control.py --port COM5 status heap
    python tools/serial_control.py --port COM5 --screenshot shot.png "view sync" sleep:1 screen
    python tools/serial_control.py --port /dev/ttyACM0 --grep "upload|home" \
        "home list" "upload start" sleep:60 "upload status"

Needs pyserial (included in the ESP-IDF Python environment). See docs/SERIAL_CONTROL.md.
"""
import argparse
import base64
import struct
import time
import zlib

import serial

PREFIX = "hs> "


def write_png(path, width, height, rgb565):
    """Write RGB565 pixels (list of ints) as an 8-bit RGB PNG."""
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        for value in rgb565[y * width:(y + 1) * width]:
            r = (value >> 11) & 0x1F
            g = (value >> 5) & 0x3F
            b = value & 0x1F
            rows += bytes(((r * 527 + 23) >> 6, (g * 259 + 33) >> 6, (b * 527 + 23) >> 6))

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(rows), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as handle:
        handle.write(png)


def decode_rle(lines):
    pixels = []
    for line in lines:
        raw = base64.b64decode(line)
        for index in range(0, len(raw) - 2, 3):
            pixels.extend([raw[index + 1] | (raw[index + 2] << 8)] * raw[index])
    return pixels


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", required=True, help="serial port, for example COM5 or /dev/ttyACM0")
    parser.add_argument("--wait", type=float, default=3.0,
                        help="seconds to wait for a reply before sending the next command")
    parser.add_argument("--grep", default=None,
                        help="print only replies and log lines containing one of these |-separated texts")
    parser.add_argument("--screenshot", default="screen.png",
                        help="PNG path for screen captures (default screen.png)")
    parser.add_argument("--scale", type=int, default=1, help="enlarge screen captures by this factor")
    parser.add_argument("commands", nargs="*")
    args = parser.parse_args()
    filters = args.grep.split("|") if args.grep else None

    port = serial.Serial()
    port.port = args.port
    port.baudrate = 115200
    port.timeout = 0.2
    # Leave DTR/RTS deasserted: on USB Serial/JTAG they reset or strap the chip.
    port.dtr = False
    port.rts = False
    port.open()

    state = {"screen": None, "lines": [], "shots": 0}

    def finish_screen():
        width, height = state["screen"]
        pixels = decode_rle(state["lines"])
        path = args.screenshot
        if state["shots"]:
            stem, dot, ext = path.rpartition(".")
            path = f"{stem}-{state['shots']}.{ext}" if dot else f"{path}-{state['shots']}"
        state["shots"] += 1
        if len(pixels) != width * height:
            print(f"!!! screen: got {len(pixels)} pixels, expected {width * height}", flush=True)
            pixels = (pixels + [0] * (width * height))[:width * height]
        if args.scale > 1:
            scaled = []
            for y in range(height):
                row = []
                for value in pixels[y * width:(y + 1) * width]:
                    row.extend([value] * args.scale)
                scaled.extend(row * args.scale)
            pixels, width, height = scaled, width * args.scale, height * args.scale
        write_png(path, width, height, pixels)
        print(f"=== saved {path}", flush=True)
        state["screen"] = None
        state["lines"] = []

    def show(line):
        if line.startswith("S:") and state["screen"] is not None:
            state["lines"].append(line[2:].strip())
            return
        if line.startswith(PREFIX + "screen ") and not line.startswith(PREFIX + "screen end"):
            parts = line.split()
            # "hs> screen <w> <h> ..." starts a dump; help text that merely names the command does not.
            if len(parts) >= 4 and parts[2].isdigit() and parts[3].isdigit():
                state["screen"] = (int(parts[2]), int(parts[3]))
                state["lines"] = []
        elif line.startswith(PREFIX + "screen end") and state["screen"] is not None:
            finish_screen()
        if filters is None or PREFIX in line or any(text in line for text in filters):
            print(line, flush=True)

    def listen(seconds, stop_on_ok=False):
        deadline = time.time() + seconds
        buffer = b""
        while time.time() < deadline:
            chunk = port.read(8192)
            if not chunk:
                continue
            deadline = max(deadline, time.time() + (0.5 if state["screen"] else 0))
            buffer += chunk
            while b"\n" in buffer:
                raw, buffer = buffer.split(b"\n", 1)
                line = raw.decode("utf-8", "replace").rstrip("\r")
                show(line)
                if stop_on_ok and line.endswith(PREFIX + "ok"):
                    return

    try:
        for command in args.commands:
            if command.startswith("sleep:"):
                listen(float(command.split(":", 1)[1]))
                continue
            print(f">>> {command}", flush=True)
            port.write((command + "\n").encode())
            port.flush()
            listen(args.wait if command != "screen" else max(args.wait, 15.0), stop_on_ok=True)
    finally:
        port.close()


if __name__ == "__main__":
    main()
