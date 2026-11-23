#!/usr/bin/env python3
"""Validate the start of a Hotspotter capture segment the way RFScoutWeb reads it.

Reads `hs> x <offset> <hex>` lines (from `sd hex <path> <offset> <bytes>` over serial control)
on stdin, or a .pcapng file given as an argument, then walks the PCAPNG blocks: section
header, interface link type (127 = 802.11 + Radiotap), enhanced packets with their Radiotap
channel and Kismet GPS option (code 2989, PEN 55922). A block cut off at the end of the
dump is reported, not treated as an error.
"""
import struct
import sys


def load():
    if len(sys.argv) > 1:
        with open(sys.argv[1], "rb") as handle:
            return handle.read()
    chunks = {}
    for line in sys.stdin:
        parts = line.strip().split()
        if len(parts) == 4 and parts[0] == "hs>" and parts[1] == "x":
            chunks[int(parts[2], 16)] = bytes.fromhex(parts[3])
    data = b""
    for offset in sorted(chunks):
        if offset != len(data):
            raise SystemExit(f"gap at offset {len(data)}")
        data += chunks[offset]
    return data


def main():
    data = load()
    position = 0
    interfaces = []
    packets = 0
    gps = 0
    while position + 12 <= len(data):
        kind, length = struct.unpack_from("<II", data, position)
        if length < 12 or length % 4:
            raise SystemExit(f"corrupt block length {length} at {position}")
        if position + length > len(data):
            print(f"(dump ends inside a block at {position})")
            break
        trailer = struct.unpack_from("<I", data, position + length - 4)[0]
        if trailer != length:
            raise SystemExit(f"trailer {trailer} != length {length} at {position}")
        body = data[position + 8:position + length - 4]
        if kind == 0x0A0D0D0A:
            magic, major, minor = struct.unpack_from("<IHH", body, 0)
            assert magic == 0x1A2B3C4D, "byte-order magic"
            print(f"SHB version {major}.{minor}")
        elif kind == 1:
            link = struct.unpack_from("<H", body, 0)[0]
            interfaces.append(link)
            print(f"IDB {len(interfaces) - 1}: link type {link}")
        elif kind == 6:
            iface, high, low, caplen, origlen = struct.unpack_from("<IIIII", body, 0)
            assert iface < len(interfaces), "unknown interface"
            frame = body[20:20 + caplen]
            radiotap_len = struct.unpack_from("<H", frame, 2)[0]
            frequency = struct.unpack_from("<H", frame, 10)[0]
            signal = struct.unpack_from("<b", frame, 14)[0]
            fc = frame[radiotap_len]
            options = body[20 + ((caplen + 3) & ~3):]
            has_gps = False
            pos = 0
            while pos + 4 <= len(options):
                code, olen = struct.unpack_from("<HH", options, pos)
                if code == 0:
                    break
                value = options[pos + 4:pos + 4 + olen]
                if code == 2989 and struct.unpack_from("<I", value, 0)[0] == 55922 and value[4] == ord("G"):
                    lon = struct.unpack_from("<I", value, 12)[0] / 1e7 - 180
                    lat = struct.unpack_from("<I", value, 16)[0] / 1e7 - 180
                    has_gps = True
                pos += 4 + ((olen + 3) & ~3)
            packets += 1
            gps += 1 if has_gps else 0
            if packets <= 8:
                stamp = ((high << 32) | low) / 1e6
                where = f" gps {lat:.5f},{lon:.5f}" if has_gps else ""
                print(f"EPB t={stamp:.3f} {frequency} MHz {signal} dBm len {caplen}/{origlen} "
                      f"type {(fc >> 2) & 3} sub {fc >> 4}{where}")
        position += length
    print(f"{packets} packets, {gps} with GPS, interfaces {interfaces}")


if __name__ == "__main__":
    main()
