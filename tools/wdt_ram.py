#!/usr/bin/env python3
"""NetRF: move NTB buffers out of .bss (stack room) into upper local SRAM, add watchdog self-reboot.
Usage: wdt_ram.py <firmware dir>  (idempotent)"""
import os, sys

fw = sys.argv[1]

def edit(rel, fn):
    p = os.path.join(fw, rel); s = open(p).read(); n = fn(s)
    if n != s:
        open(p, "w").write(n); print("patched", rel)
    else:
        print("unchanged", rel)

def usb(s):
    if "NETRF_NTB_RAM" in s:
        return s
    s = s.replace("#define NTB_IN_MAX  6144u", "#define NTB_IN_MAX  8192u")
    s = s.replace("static uint8_t ntb_out_buf[NTB_OUT_MAX] ATTR_ALIGNED(4);\nstatic uint8_t ntb_in_buf[2][NTB_IN_MAX] ATTR_ALIGNED(4);\n",
        "/* NTB buffers live in the upper 32 KB of local SRAM bank 0 (0x10010000..0x10017FFF on the LPC4320). The HackRF\n"
        " * linker script only claims the first 64 KB of that 96 KB bank, Mayhem hands HackRF mode the whole bank, and\n"
        " * keeping these 20 KB out of .bss leaves the stack its room (a full .bss overflowed the stack into statics). */\n"
        "#define NETRF_NTB_RAM 0x10010000u\n"
        "#define ntb_out_buf ((uint8_t*) NETRF_NTB_RAM)\n"
        "#define ntb_in_buf ((uint8_t(*)[NTB_IN_MAX])(NETRF_NTB_RAM + NTB_OUT_MAX))\n")
    s += ("\n/* ---- Watchdog self-reboot (dev loop: a hang or fault returns to Mayhem with no button) ---- */\n"
          "#define WWDT_MOD  (*(volatile uint32_t*) 0x40080000u)\n"
          "#define WWDT_TC   (*(volatile uint32_t*) 0x40080004u)\n"
          "#define WWDT_FEED (*(volatile uint32_t*) 0x40080008u)\n"
          "static inline void wwdt_feed_seq(void)\n{\n\t__asm__ volatile(\"cpsid i\");\n\tWWDT_FEED = 0xAA;\n\tWWDT_FEED = 0x55;\n\t__asm__ volatile(\"cpsie i\");\n}\n"
          "void netrf_watchdog_start(void)\n{\n\tWWDT_TC = 0x00FFFFFFu; /* IRC/4 = 3 MHz: about 5.6 s */\n\tWWDT_MOD = 0x3; /* WDEN | WDRESET */\n\twwdt_feed_seq();\n}\n"
          "void netrf_watchdog_feed(void)\n{\n\tif (WWDT_MOD & 1u) wwdt_feed_seq();\n}\n"
          "void netrf_reboot_now(void)\n{\n\tWWDT_TC = 0xFFu;\n\tWWDT_MOD = 0x3;\n\tWWDT_FEED = 0xAA;\n\tWWDT_FEED = 0x55;\n\twhile (1) {}\n}\n")
    # feed from the network pump, which every idle / RX loop calls
    s = s.replace("void netrf_poll(void)\n{\n", "void netrf_poll(void)\n{\n\tnetrf_watchdog_feed();\n", 1)
    return s
edit("hackrf_usb/netrf_usb.c", usb)

def hdr(s):
    if "netrf_watchdog_start" in s:
        return s
    return s + "\nvoid netrf_watchdog_start(void);\nvoid netrf_watchdog_feed(void);\nvoid netrf_reboot_now(void);\n"
edit("hackrf_usb/netrf.h", hdr)

def main(s):
    if "netrf_watchdog_start();" in s:
        return s
    a = "\tNETRF_CRUMB(1);\n#endif\n"
    assert a in s
    return s.replace(a, "\tNETRF_CRUMB(1);\n\tnetrf_watchdog_start();\n#endif\n", 1)
edit("hackrf_usb/hackrf_usb.c", main)

def fault(s):
    if "netrf_reboot_now" in s:
        return s
    a = "\t\tc[6] = *(volatile uint32_t*) 0xE000ED28; c[7] = *(volatile uint32_t*) 0xE000ED2C;\n\t}\n#endif\n"
    assert a in s
    s = s.replace(a, a.replace("\t}\n#endif\n", "\t}\n\t{\n\t\textern void netrf_reboot_now(void);\n\t\tnetrf_reboot_now();\n\t}\n#endif\n"), 1)
    return s
edit("common/fault_handler.c", fault)
