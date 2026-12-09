#!/usr/bin/env python3
"""NetRF stage 2 hooks (idempotent): real RX through NetRF, network pumped in every idle/RX loop,
stock mode dispatcher back in charge. Usage: patch2.py <firmware dir>"""
import os, re, sys

fw = sys.argv[1]

def edit(rel, fn):
    p = os.path.join(fw, rel)
    s = open(p).read()
    n = fn(s)
    if n != s:
        open(p, "w").write(n); print("patched", rel)
    else:
        print("unchanged", rel)

def main(s):
    # Stage 1 replaced the dispatcher; stage 2 keeps the stock dispatcher (off/rx modes pump NetRF).
    return re.sub(r"\n#ifdef NETRF /\* NETRF_MAIN_LOOP \*/\n\twhile \(true\) \{\n\t\tnetrf_poll\(\);\n\t\}\n#endif\n", "\n", s)
edit("hackrf_usb/hackrf_usb.c", main)

def xcvr(s):
    if "NETRF_RX" in s:
        return s
    s = s.replace('#include "usb_api_transceiver.h"\n', '#include "usb_api_transceiver.h"\n#ifdef NETRF\n#include "netrf.h"\n#endif\n', 1)
    old_rx = re.search(r"void rx_mode\(uint32_t seq\)\n\{\n.*?\n\}\n", s, re.S).group(0)
    new_rx = ("#ifdef NETRF /* NETRF_RX */\nvoid rx_mode(uint32_t seq)\n{\n\ttransceiver_startup(TRANSCEIVER_MODE_RX);\n"
              "\tbaseband_streaming_enable(&sgpio_config);\n\tnetrf_rx_begin();\n"
              "\twhile (transceiver_request.seq == seq) {\n\t\tnetrf_rx_pump();\n\t\tnetrf_poll();\n\t}\n"
              "\tnetrf_rx_end();\n\ttransceiver_shutdown();\n}\n#else\n" + old_rx + "#endif\n")
    s = s.replace(old_rx, new_rx, 1)
    old_off = "\twhile (transceiver_request.seq == seq) {}\n"
    assert old_off in s
    s = s.replace(old_off, "#ifdef NETRF\n\twhile (transceiver_request.seq == seq) {\n\t\tnetrf_poll();\n\t}\n#else\n" + old_off + "#endif\n", 1)
    return s
edit("hackrf_usb/usb_api_transceiver.c", xcvr)

edit("hackrf_usb/CMakeLists.txt", lambda s: s if "netrf_radio.c" in s else s.replace("netrf_usb.c netrf_net.c)", "netrf_usb.c netrf_net.c netrf_radio.c)"))
