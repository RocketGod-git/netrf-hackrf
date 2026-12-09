#!/usr/bin/env python3
"""NetRF hooks for upstream HackRF main (2026-11+), idempotent. Usage: patch_main.py <firmware dir>
Run after patch.py has done usb_descriptor.c / usb_endpoint.c / CMakeLists.txt."""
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

def must(s, old):
    assert old in s, "missing: " + old[:70]

def main(s):
    if "NETRF_HOOKS" in s:
        return s
    inc = '#include "usb_endpoint.h"\n'
    must(s, inc)
    s = s.replace(inc, inc + "#ifdef NETRF /* NETRF_HOOKS */\n#include \"netrf.h\"\n#endif\n", 1)
    old = "\t.standard = usb_standard_request,\n\t.class = 0,\n"
    must(s, old)
    s = s.replace(old, "#ifdef NETRF\n\t.standard = netrf_standard_request,\n\t.class = netrf_class_request,\n#else\n" + old + "#endif\n", 1)
    old = "void usb_configuration_changed(usb_device_t* const device)\n{\n"
    must(s, old)
    s = s.replace(old, old + "#ifdef NETRF\n\tnetrf_usb_configuration_changed(device);\n#endif\n", 1)
    old = "\tusb_queue_init(&usb_endpoint_bulk_in_queue);\n"
    must(s, old)
    s = s.replace(old, old + "#ifdef NETRF\n\tnetrf_usb_init();\n#endif\n", 1)
    return s
edit("hackrf_usb/hackrf_usb.c", main)

def xcvr(s):
    if "NETRF_RX" in s:
        return s
    inc = '#include "usb_endpoint.h"\n'
    must(s, inc)
    s = s.replace(inc, inc + "#ifdef NETRF\n#include \"netrf.h\"\n#endif\n", 1)
    old_off = "\twhile (transceiver_request.seq == seq) {\n\t\tradio_update(&radio);\n\t}\n"
    must(s, old_off)
    s = s.replace(old_off, "\twhile (transceiver_request.seq == seq) {\n\t\tradio_update(&radio);\n#ifdef NETRF\n\t\tnetrf_poll();\n#endif\n\t}\n", 1)
    # RX: NetRF consumes the bulk ring instead of USB bulk transfers.
    old_rx = ("\twhile (transceiver_request.seq == seq) {\n\t\tstart_dma_if_possible(DIRECTION_RX, DMA_TRANSFER_SIZE);\n"
              "\t\tstart_usb_if_possible(DIRECTION_RX);\n\t\tradio_update(&radio);\n\t}\n")
    must(s, old_rx)
    new_rx = ("#ifdef NETRF /* NETRF_RX */\n\tnetrf_rx_begin();\n\twhile (transceiver_request.seq == seq) {\n"
              "\t\tstart_dma_if_possible(DIRECTION_RX, DMA_TRANSFER_SIZE);\n\t\tnetrf_rx_if_possible();\n"
              "\t\tradio_update(&radio);\n\t\tnetrf_poll();\n\t}\n\tnetrf_rx_end();\n#else\n" + old_rx + "#endif\n")
    s = s.replace(old_rx, new_rx, 1)
    # The consumer itself, placed right before rx_mode (it uses the file-static counters).
    func = ("#ifdef NETRF\n/* NetRF: move samples the DMA already copied into the bulk ring out as UDP packets, then mark them\n"
            " * consumed (usb_completed) so start_dma_if_possible sees the space again. */\n"
            "static void netrf_rx_if_possible(void)\n{\n\tconst uint32_t P = netrf_rx_payload();\n\tif (P == 0) {\n\t\treturn;\n\t}\n"
            "\tfor (int guard = 0; guard < 32; guard++) {\n\t\tconst uint32_t avail = m0_state.m4_count - usb_completed;\n"
            "\t\tif (avail < P) {\n\t\t\treturn;\n\t\t}\n\t\tconst uint32_t off = usb_completed & USB_BULK_BUFFER_MASK;\n"
            "\t\tuint32_t first = USB_BULK_BUFFER_SIZE - off;\n\t\tif (first > P) {\n\t\t\tfirst = P;\n\t\t}\n"
            "\t\tif (!netrf_rx_emit(&usb_bulk_buffer[off], first, &usb_bulk_buffer[0], P - first)) {\n\t\t\treturn;\n\t\t}\n"
            "\t\tusb_completed += P;\n\t\tusb_started = usb_completed;\n\t}\n}\n#endif\n\n")
    s = s.replace("void rx_mode(uint32_t seq)\n", func + "void rx_mode(uint32_t seq)\n", 1)
    return s
edit("hackrf_usb/usb_api_transceiver.c", xcvr)

edit("hackrf_usb/CMakeLists.txt", lambda s: s if "netrf_radio.c" in s else s.replace("netrf_usb.c netrf_net.c)", "netrf_usb.c netrf_net.c netrf_radio.c)"))
