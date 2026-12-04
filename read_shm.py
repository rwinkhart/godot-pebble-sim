#!/usr/bin/env python3
"""Read the native simulator's shared-memory frame sink and write a PNG.

The layout is PebbleOS/drivers/display/sdl/sim_shm.h. Start the simulator with
``-F /pebble-sim``, then:

    python3 read_shm.py /pebble-sim --png frame.png

This needs no Godot: it is the quickest way to check that the frame sink works.
"""

import argparse
import mmap
import os
import struct
import sys
import time
import zlib

MAGIC = 0x50424C53
VERSION = 1
FORMAT_XRGB2222 = 1
FRAME_OFFSET = 1024
MAX_MASK = 512

# magic, version, sequence, width, height, format, frame_bytes, mask_rows
HEADER = struct.Struct("<8I")
SEQUENCE_OFFSET = 8
MASK_OFFSET = 8 * 4


def _shm_open(name):
    # Linux exposes POSIX shared memory as a file under /dev/shm.
    try:
        return os.open("/dev/shm/" + name.lstrip("/"), os.O_RDONLY)
    except OSError as e:
        raise RuntimeError(
            f"cannot open shared memory {name!r}: is the simulator running with -F? ({e})"
        ) from e


def read_stable(buf, timeout=10.0):
    """A frame whose seqlock did not move under us: width, height, raw, mask."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        seq1 = struct.unpack_from("<I", buf, SEQUENCE_OFFSET)[0]
        if seq1 == 0 or (seq1 & 1):
            time.sleep(0.001)
            continue

        magic, version, _seq, width, height, fmt, nbytes, mask_rows = HEADER.unpack_from(
            buf, 0
        )
        if magic != MAGIC or version != VERSION or fmt != FORMAT_XRGB2222:
            time.sleep(0.001)
            continue
        if width == 0 or height == 0 or nbytes != width * height:
            time.sleep(0.001)
            continue
        if FRAME_OFFSET + nbytes > len(buf):
            raise RuntimeError(
                f"frame ({nbytes} bytes) does not fit the {len(buf)}-byte mapping"
            )

        raw = bytes(buf[FRAME_OFFSET : FRAME_OFFSET + nbytes])
        rows = min(mask_rows, MAX_MASK)
        mask = bytes(buf[MASK_OFFSET : MASK_OFFSET + rows]) if rows else b""

        seq2 = struct.unpack_from("<I", buf, SEQUENCE_OFFSET)[0]
        if seq1 == seq2:
            return width, height, raw, mask

        time.sleep(0.001)

    raise RuntimeError("no stable frame before the timeout")


def decode(width, height, raw, mask):
    """XRGB2222 bytes to RGB rows, blacking out the round display's corners."""
    rows = []
    for y in range(height):
        qy = min(y, height - 1 - y)
        row = bytearray(width * 3)
        for x in range(width):
            qx = min(x, width - 1 - x)
            if mask and qy < len(mask) and qx < mask[qy]:
                r = g = b = 0
            else:
                c = raw[y * width + x]
                r = ((c >> 4) & 0x3) * 0x55
                g = ((c >> 2) & 0x3) * 0x55
                b = (c & 0x3) * 0x55
            off = x * 3
            row[off] = r
            row[off + 1] = g
            row[off + 2] = b
        rows.append(row)
    return rows


def write_png(path, width, rows):
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    raw = b"".join(b"\x00" + bytes(row) for row in rows)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, len(rows), 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw)))
        f.write(chunk(b"IEND", b""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", nargs="?", default="/pebble-sim", help="shared memory name")
    parser.add_argument("--png", help="write the last frame here")
    args = parser.parse_args()

    fd = _shm_open(args.name)
    try:
        # The writer creates the object and then sizes it; wait out that gap.
        deadline = time.monotonic() + 10.0
        size = os.fstat(fd).st_size
        while size < FRAME_OFFSET and time.monotonic() < deadline:
            time.sleep(0.01)
            size = os.fstat(fd).st_size
        if size < FRAME_OFFSET:
            raise RuntimeError(
                f"{args.name!r} is {size} bytes: the simulator has not sized it yet"
            )

        buf = mmap.mmap(fd, size, access=mmap.ACCESS_READ)

        width, height, raw, mask = read_stable(buf)
        print(f"{args.name}: {width}x{height}, {len(raw)} bytes, {len(mask)} mask rows")

        if args.png:
            write_png(args.png, width, decode(width, height, raw, mask))
            print(f"wrote {args.png}")
    finally:
        os.close(fd)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        sys.exit(1)
