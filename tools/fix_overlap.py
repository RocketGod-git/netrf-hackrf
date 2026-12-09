#!/usr/bin/env python3
"""NetRF: move NTB IN buffers off usb_bulk_buffer (0x10010000 in the RAM_MODE build) into the gap above the image
(0x1000DE00..0x1000FE00), OUT buffer back to .bss at 2 KB, and skip ahead (counted) when the DMA laps the reader.
Usage: fix_overlap.py <firmware dir> (idempotent)"""
import os, sys

fw = sys.argv[1]

def edit(rel, fn):
    p = os.path.join(fw, rel); s = open(p).read(); n = fn(s)
    if n != s:
        open(p, "w").write(n); print("patched", rel)
    else:
        print("unchanged", rel)

def usb(s):
    if "NETRF_NTB_IN_RAM" in s:
        return s
    s = s.replace("#define NTB_OUT_MAX 4096u", "#define NTB_OUT_MAX 2048u")
    s = s.replace("#define NTB_IN_MAX  8192u", "#define NTB_IN_MAX  4096u")
    old_start = s.index("/* NTB buffers live in the upper 32 KB")
    old_end = s.index("#define ntb_in_buf ((uint8_t(*)[NTB_IN_MAX])(NETRF_NTB_RAM + NTB_OUT_MAX))\n") + \
        len("#define ntb_in_buf ((uint8_t(*)[NTB_IN_MAX])(NETRF_NTB_RAM + NTB_OUT_MAX))\n")
    new = ("/* RAM placement (RAM_MODE build launched by Mayhem): usb_bulk_buffer, the RX sample ring the GPDMA writes,\n"
           " * sits at 0x10010000, so nothing of ours may live there. The two IN buffers use the gap between the end of\n"
           " * the loaded image (about 0x1000DCC8) and the boot crumbs at 0x1000FF00; the build script checks the image\n"
           " * never grows past 0x1000DE00. The small OUT buffer stays in .bss, leaving the stack ~15 KB. */\n"
           "#define NETRF_NTB_IN_RAM 0x1000DE00u\n"
           "static uint8_t ntb_out_buf[NTB_OUT_MAX] ATTR_ALIGNED(4);\n"
           "#define ntb_in_buf ((uint8_t(*)[NTB_IN_MAX]) NETRF_NTB_IN_RAM)\n")
    return s[:old_start] + new + s[old_end:]
edit("hackrf_usb/netrf_usb.c", usb)

def xcvr(s):
    if "NETRF_LAP_GUARD" in s:
        return s
    a = "\t\tconst uint32_t avail = m0_state.m4_count - usb_completed;\n"
    assert a in s
    guard = ("\t\tconst uint32_t avail = m0_state.m4_count - usb_completed;\n"
             "\t\t/* NETRF_LAP_GUARD: the stock RX space check never holds the DMA back, so if we fall too far behind the\n"
             "\t\t * ring has been overwritten. Jump to recent data and count it as a NetRF-side drop. */\n"
             "\t\tif (avail > USB_BULK_BUFFER_SIZE - DMA_TRANSFER_SIZE) {\n"
             "\t\t\tnetrf_rx_note_skip(avail - DMA_TRANSFER_SIZE);\n"
             "\t\t\tusb_completed = m0_state.m4_count - DMA_TRANSFER_SIZE;\n"
             "\t\t\tusb_started = usb_completed;\n"
             "\t\t\tcontinue;\n"
             "\t\t}\n")
    return s.replace(a, guard, 1)
edit("hackrf_usb/usb_api_transceiver.c", xcvr)

def net(s):
    if "netrf_rx_note_skip" in s:
        return s
    s = s.replace("static uint32_t rx_seq;\n", "static uint32_t rx_seq;\nstatic uint32_t rx_skipped; /* bytes dropped because the DMA lapped us */\n", 1)
    s = s.replace("void netrf_rx_begin(void) { rx_seq = 0; rx_active = true; }",
                  "void netrf_rx_begin(void) { rx_seq = 0; rx_skipped = 0; rx_active = true; }\n"
                  "void netrf_rx_note_skip(uint32_t bytes) { rx_skipped += bytes; }", 1)
    # report radio shortfalls + NetRF skips together in the header's drop field
    s = s.replace("\twbe32(d + 8, m0_state.num_shortfalls);\n", "\twbe32(d + 8, m0_state.num_shortfalls + rx_skipped);\n", 1)
    return s
edit("hackrf_usb/netrf_net.c", net)

edit("hackrf_usb/netrf.h", lambda s: s if "netrf_rx_note_skip" in s else s + "void netrf_rx_note_skip(uint32_t bytes);\n")
