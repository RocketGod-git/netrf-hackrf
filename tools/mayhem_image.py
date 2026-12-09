#!/usr/bin/env python3
"""Inspect or patch a PortaPack Mayhem 4 MB SPI flash image.
  mayhem_image.py info  <flash.bin>
  mayhem_image.py swap  <flash.bin> <tag> <raw_ram_image.bin> <out.bin>
     Replaces chunk <tag> (e.g. HRF1, Mayhem's HackRF-mode image) with <raw_ram_image.bin>, LZ4-compressed exactly
     like Mayhem's make_image_chunk.py (lz4 -9 frame, frame header stripped, padded to 4 bytes), rebuilds the
     chunk chain, re-pads with 0xFF and recomputes the trailing checksum (all u32 words sum to 0)."""
import struct, subprocess, sys, tempfile, os

def words_sum(b):
    return sum(struct.unpack_from("<%dI" % (len(b) // 4), b)) & 0xFFFFFFFF

def find_chunks(img):
    # The baseband chain follows the application. Find a known first-class tag, then walk back is impossible,
    # so scan 4-byte aligned positions for a chain of valid chunks that ends in a null chunk.
    best = None
    for start in range(0, len(img) - 8, 4):
        tag = img[start:start + 4]
        if not all(48 <= c <= 90 for c in tag):  # '0'..'Z'
            continue
        pos, chunks = start, []
        while pos + 8 <= len(img):
            t = img[pos:pos + 4]
            ln = struct.unpack_from("<I", img, pos + 4)[0]
            if t == b"\0\0\0\0":
                if ln == 0 and len(chunks) >= 3:
                    best = (start, chunks, pos + 8)
                break
            if not all(48 <= c <= 90 for c in t) or ln > len(img):
                break
            chunks.append((t.decode(), pos, ln + 4))  # stored length excludes 4 bytes (see make_image_chunk.py)
            pos += 8 + ln + 4 - 4 if False else pos + 8 + ln  # placeholder, fixed below
            break
        if best:
            break
    return best

def walk(img, start):
    pos, chunks = start, []
    while True:
        t = img[pos:pos + 4]
        ln = struct.unpack_from("<I", img, pos + 4)[0]
        if t == b"\0\0\0\0":
            return chunks, pos + 8
        # make_image_chunk: header packs len(data)-4, data length is a multiple of 4.
        dlen = ln + 4
        chunks.append((t.decode(errors="replace"), pos, dlen))
        pos += 8 + dlen

def locate(img):
    for start in range(0, len(img) - 8, 4):
        t = img[start:start + 4]
        if not (t[0] == ord("P") and all(48 <= c <= 90 for c in t)):
            continue
        try:
            chunks, end = walk(img, start)
        except Exception:
            continue
        if len(chunks) >= 10 and end <= len(img) and all(all(48 <= ord(ch) <= 90 for ch in c[0]) for c in chunks):
            return start, chunks, end
    raise SystemExit("no chunk chain found")

def lz4_chunk_data(raw):
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, "in.bin"); dst = os.path.join(d, "out.lz4")
        open(src, "wb").write(raw)
        subprocess.check_call(["lz4", "-f", "-9", "-q", src, dst])
        b = bytearray(open(dst, "rb").read())
    b = b[15:] if (b[4] & 8) == 8 else b[7:]
    while len(b) & 3:
        b.append(0)
    return bytes(b)

img = bytearray(open(sys.argv[2], "rb").read())
size = len(img)
print(f"image {size} bytes, checksum word sum = {words_sum(img):#010x} (0 means intact)")
start, chunks, end = locate(img)
print(f"chunk chain {start:#x}..{end:#x}, {len(chunks)} chunks")
if sys.argv[1] == "info":
    for t, p, l in chunks:
        if t.startswith("H") or t in ("PADR",):
            print(f"  {t} at {p:#x} data {l} bytes")
    sys.exit(0)

tag = sys.argv[3]
raw = open(sys.argv[4], "rb").read()
new = lz4_chunk_data(raw)
out = bytearray(img[:start])
for t, p, l in chunks:
    if t == tag:
        out += tag.encode() + struct.pack("<I", len(new) - 4) + new
        print(f"  {tag}: {l} -> {len(new)} bytes")
    else:
        out += img[p:p + 8 + l]
out += b"\0\0\0\0" + struct.pack("<I", 0)
if len(out) > size - 4:
    raise SystemExit("patched image too large")
out += b"\xff" * (size - 4 - len(out))
out += struct.pack("<I", (-words_sum(out)) & 0xFFFFFFFF)
assert words_sum(out) == 0
open(sys.argv[5], "wb").write(out)
print(f"wrote {sys.argv[5]}, checksum ok")
