#!/usr/bin/env python3
"""NetRF host test: hello, echo, stats, and a verified throughput run. Usage: netrf_test.py [seconds] [payload]"""
import socket, struct, sys, time

DEV = ("10.77.0.1", 7700)
secs = float(sys.argv[1]) if len(sys.argv) > 1 else 5
payload = int(sys.argv[2]) if len(sys.argv) > 2 else 1400

c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
c.settimeout(1.0)

def req(cmd, body=b""):
    c.sendto(b"NR\x01" + cmd + body, DEV)
    d, _ = c.recvfrom(2048)
    assert d[:3] == b"NR\x01" and d[3] == cmd[0] | 0x80, d[:8]
    return d[4:]

print("hello:", req(b"H").decode(errors="replace"))
blob = bytes(range(256)) * 4
assert req(b"E", blob) == blob, "echo mismatch"
print("echo: 1024 bytes ok")

names = ["ntb_out", "ntb_out_bad", "frames_in", "ntb_in", "frames_out", "tx_full", "alt_sets", "ntb_in_size",
         "rx_arp", "rx_icmp", "rx_udp", "rx_dhcp", "rx_ctrl", "rx_other", "stream_seq", "streaming"]
def stats():
    v = struct.unpack(">16I", req(b"T")[:64])
    return dict(zip(names, v))
print("stats:", stats())

d = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
d.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 * 1024 * 1024)
d.bind(("0.0.0.0", 0))
d.settimeout(0.5)
port = d.getsockname()[1]
req(b"S", struct.pack(">HHI", port, payload, 0))

got = 0; bytes_ = 0; bad = 0; lost = 0; expect = 0; t0 = time.time(); first = None
while time.time() - t0 < secs:
    try:
        p, _ = d.recvfrom(4096)
    except socket.timeout:
        continue
    if first is None: first = time.time()
    if p[:4] != b"NRD0": bad += 1; continue
    seq = struct.unpack(">I", p[4:8])[0]
    if seq > expect: lost += seq - expect
    expect = seq + 1
    body = p[8:]
    s = seq & 0xff
    want = bytes(((s + i) & 0xff) for i in range(len(body))) if got < 200 else None
    if want is not None and body != want: bad += 1
    got += 1; bytes_ += len(body)
dt = time.time() - (first or t0)
c.settimeout(1.0)
end = struct.unpack(">I", req(b"X")[:4])[0]
print(f"stream: {got} packets, {bytes_/1e6:.1f} MB in {dt:.2f}s = {bytes_/dt/1e6:.2f} MB/s ({bytes_*8/dt/1e6:.0f} Mbit/s)")
print(f"        device sent {end}, lost {lost} ({100*lost/max(1,end):.2f}%), bad {bad}")
print("stats:", stats())
