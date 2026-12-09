#!/usr/bin/env python3
"""NetRF real-RF test: tune, stream 8-bit IQ, report throughput/drops/levels, and count CRC-valid ADS-B
frames (our own small decoder: preamble match, 112-bit PPM, CRC-24) as proof the samples are real RF.
Usage: netrf_rx_test.py [seconds] [freq_hz] [rate_hz] [lna] [vga] [amp]"""
import socket, struct, sys, time
import numpy as np

DEV = ("10.77.0.1", 7700)
a = sys.argv[1:]
secs = float(a[0]) if len(a) > 0 else 10
freq = int(float(a[1])) if len(a) > 1 else 1090_000_000
rate = int(float(a[2])) if len(a) > 2 else 2_000_000
lna = int(a[3]) if len(a) > 3 else 32
vga = int(a[4]) if len(a) > 4 else 30
amp = int(a[5]) if len(a) > 5 else 1

c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); c.settimeout(1.0)
def req(cmd, body=b""):
    for _ in range(3):
        c.sendto(b"NR\x01" + cmd + body, DEV)
        try:
            d, _ = c.recvfrom(2048)
        except socket.timeout:
            continue
        if d[:3] == b"NR\x01" and d[3] == cmd[0] | 0x80:
            return d[4:]
    raise SystemExit(f"no reply to {cmd}")

print("hello:", req(b"H").decode(errors="replace"))
print("freq  ->", req(b"F", struct.pack(">Q", freq))[0])
print("rate  ->", req(b"R", struct.pack(">II", rate, 1))[0])
print("filter->", req(b"W", struct.pack(">I", int(rate * 0.75)))[0])
print("lna   ->", req(b"L", bytes([lna]))[0], " vga ->", req(b"V", bytes([vga]))[0], " amp ->", req(b"A", bytes([amp]))[0])

d = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
d.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 * 1024 * 1024)
d.bind(("0.0.0.0", 0)); d.settimeout(0.5)
port = d.getsockname()[1]
req(b"M", bytes([1]) + struct.pack(">HH", port, 1400))

chunks = []; got = 0; lost = 0; expect = None; short0 = short1 = None; t0 = time.time(); first = None
while time.time() - t0 < secs:
    try:
        p, _ = d.recvfrom(4096)
    except socket.timeout:
        continue
    if p[:4] != b"NRD1":
        continue
    if first is None: first = time.time()
    seq, sf = struct.unpack(">II", p[4:12])
    if short0 is None: short0 = sf
    short1 = sf
    if expect is not None and seq > expect: lost += seq - expect
    expect = seq + 1
    chunks.append(p[12:]); got += 1
req(b"M", bytes([0]) + struct.pack(">HH", 0, 1400))
dt = time.time() - (first or t0)
raw = b"".join(chunks)
print(f"stream: {got} packets, {len(raw)/1e6:.1f} MB in {dt:.2f}s = {len(raw)/max(dt,1e-9)/1e6:.2f} MB/s "
      f"({len(raw)/2/max(dt,1e-9)/1e6:.2f} Msps, expected {rate/1e6:.2f}); lost {lost}; radio shortfalls {0 if short0 is None else short1 - short0}")
if not raw:
    raise SystemExit("no IQ received")

iq = np.frombuffer(raw, dtype=np.int8).astype(np.float32)
i, q = iq[0::2], iq[1::2]
print(f"levels: I mean {i.mean():+.2f} rms {i.std():.2f}  Q mean {q.mean():+.2f} rms {q.std():.2f}  max |x| {np.abs(iq).max():.0f}")

if rate == 2_000_000 and abs(freq - 1090_000_000) < 1_000_000:
    m = i * i + q * q
    n = len(m) - 16 - 224
    hi = (m[0:n] + m[2:n + 2] + m[7:n + 7] + m[9:n + 9]) / 4
    lo = (m[1:n + 1] + m[3:n + 3] + m[4:n + 4] + m[5:n + 5] + m[6:n + 6] + m[8:n + 8]) / 6
    floor = np.median(m) + 1e-6
    cand = np.nonzero((hi > 2.5 * lo) & (hi > 6 * floor))[0]
    def crc24(bits):
        poly = 0xFFF409; reg = 0
        for b in bits[:88]:
            reg = ((reg << 1) | b)
            if reg & 0x1000000: reg ^= (poly | 0x1000000)
        for _ in range(24):
            reg <<= 1
            if reg & 0x1000000: reg ^= (poly | 0x1000000)
        return reg & 0xFFFFFF
    good = 0; icaos = set(); last = -1000
    for s in cand:
        if s - last < 240: continue
        b0 = m[s + 16:s + 16 + 224:2]; b1 = m[s + 17:s + 17 + 224:2]
        bits = (b0 > b1).astype(np.uint8)
        if (int(bits[0]) << 4 | int(bits[1]) << 3 | int(bits[2]) << 2 | int(bits[3]) << 1 | int(bits[4])) not in (17, 18):
            continue
        pi = 0
        for k in range(88, 112): pi = (pi << 1) | int(bits[k])
        if crc24(list(bits)) == pi:
            good += 1; last = s
            icao = 0
            for k in range(8, 32): icao = (icao << 1) | int(bits[k])
            icaos.add(f"{icao:06X}")
    print(f"ADS-B: {good} CRC-valid DF17/18 frames from {len(icaos)} aircraft {sorted(icaos)[:12]}")
