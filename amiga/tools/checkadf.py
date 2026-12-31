#!/usr/bin/env python3
"""Checks what mkadf.py wrote: the boot block's checksum, the program's hunks, and that both hold the same image.

usage: checkadf.py rygar.adf rygar
"""
import struct, sys

adf = open(sys.argv[1], "rb").read()
assert len(adf) == 901120, f"rygar.adf: expected 901120 bytes, got {len(adf)}"
assert adf[:4] == b"DOS\x00", f"rygar.adf: bad DOS header {adf[:4]!r}"
s = 0
for i in range(0, 1024, 4):
    s += int.from_bytes(adf[i:i + 4], "big")
    s = (s & 0xFFFFFFFF) + (s >> 32)
assert s == 0xFFFFFFFF, f"rygar.adf: bad bootblock checksum {s:#010x}"
print(f"amiga/build/rygar.adf: {len(adf)} bytes, DOS0 bootblock checksum valid")

path = sys.argv[2]
data = open(path, "rb").read()
hdr, nstr, nhunks, first, last = struct.unpack(">5I", data[:20])
assert hdr == 0x3F3, f"{path}: bad HUNK_HEADER {hdr:#x}"
sizes = struct.unpack(f">{nhunks}I", data[20:20 + 4 * nhunks])
chips = [(i, (sz & 0x3FFFFFFF) * 4) for i, sz in enumerate(sizes) if sz & 0x40000000]
print(f"{path}: {len(data)} bytes, {nhunks} hunks, CHIP hunks={chips}")
assert nhunks == 2 and len(chips) == 1 and chips[0][0] == 1, (
    f"{path}: expected 2 hunks with hunk 1 MEMF_CHIP, got {nhunks} hunks, chips={chips}"
)
pos = 20 + 4 * nhunks
htype, hlen = struct.unpack(">2I", data[pos:pos + 8])
pos += 8 + hlen * 4
assert htype == 0x3E9
while True:
    tag = struct.unpack(">I", data[pos:pos + 4])[0]
    pos += 4
    if tag == 0x3F2:
        break
    if tag == 0x3EC:
        while True:
            cnt = struct.unpack(">I", data[pos:pos + 4])[0]
            pos += 4
            if cnt == 0:
                break
            pos += 4 + cnt * 4
    else:
        raise AssertionError(f"unexpected hunk tag {tag:#x}")
htype1, hlen1 = struct.unpack(">2I", data[pos:pos + 8])
pos += 8
assert htype1 == 0x3EA and data[pos:pos + hlen1 * 4] == adf[1024:1024 + hlen1 * 4], (
    f"{path}: Hunk 1 payload does not match rygar.adf image"
)
