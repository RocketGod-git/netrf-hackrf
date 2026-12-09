#!/usr/bin/env python3
"""Minimal HackRF SPI flash tool over the stock vendor requests (pyusb), for when libhackrf can't see the
board. Usage:
  hackrf_flash.py info
  hackrf_flash.py read  <file>            (reads the whole flash; size found by probing)
  hackrf_flash.py write <file>            (chip erase, page program, then read-back verify)
"""
import sys, time
import usb.core, usb.util, usb.backend.libusb1 as lb

be = lb.get_backend(find_library=lambda x: "/opt/homebrew/lib/libusb-1.0.dylib")
dev = usb.core.find(idVendor=0x1D50, idProduct=0x6089, backend=be)
if dev is None:
    sys.exit("no HackRF (1d50:6089) found")
VIN, VOUT = 0xC0, 0x40
ERASE, WRITE, READ, BOARD_ID, VERSION, STATUS = 10, 11, 12, 14, 15, 33
PAGE = 256

def read_page(addr, n=PAGE):
    return bytes(dev.ctrl_transfer(VIN, READ, addr >> 16, addr & 0xFFFF, n, timeout=2000))

def flash_size():
    # Probe powers of two from 1 MB up: a read past the end stalls.
    size = 0x100000
    while size < 0x4000000:
        try:
            read_page(size * 2 - PAGE)
            size *= 2
        except usb.core.USBError:
            break
    return size

cmd = sys.argv[1] if len(sys.argv) > 1 else "info"
if cmd == "info":
    print("board id:", dev.ctrl_transfer(VIN, BOARD_ID, 0, 0, 1)[0])
    print("version :", bytes(dev.ctrl_transfer(VIN, VERSION, 0, 0, 255)).decode(errors="replace"))
    print("flash   :", hex(flash_size()), "bytes")
elif cmd == "read":
    size = flash_size()
    out = bytearray()
    t0 = time.time()
    for a in range(0, size, PAGE):
        out += read_page(a)
    open(sys.argv[2], "wb").write(out)
    print(f"read {len(out)} bytes in {time.time()-t0:.1f}s -> {sys.argv[2]}")
elif cmd == "write":
    data = open(sys.argv[2], "rb").read()
    size = flash_size()
    assert len(data) <= size, "image larger than flash"
    print(f"erasing ({size} byte flash)...")
    dev.ctrl_transfer(VOUT, ERASE, 0, 0, None, timeout=60000)
    t0 = time.time()
    for a in range(0, len(data), PAGE):
        chunk = data[a:a + PAGE]
        for attempt in range(5):
            try:
                dev.ctrl_transfer(VOUT, WRITE, a >> 16, a & 0xFFFF, chunk, timeout=5000)
                break
            except usb.core.USBError:
                time.sleep(0.05)
        else:
            sys.exit(f"write failed at {a:#x}")
    print(f"wrote {len(data)} bytes in {time.time()-t0:.1f}s, verifying...")
    for a in range(0, len(data), PAGE):
        chunk = data[a:a + PAGE]
        if read_page(a, len(chunk)) != chunk:
            sys.exit(f"VERIFY FAILED at {a:#x}")
    print("verify ok")
else:
    sys.exit(__doc__)
