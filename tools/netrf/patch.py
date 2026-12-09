#!/usr/bin/env python3
"""Applies the NetRF hooks to a HackRF firmware tree (idempotent). Usage: patch.py <firmware dir>"""
import re, sys, os

fw = sys.argv[1]

def edit(rel, fn):
    p = os.path.join(fw, rel)
    s = open(p).read()
    n = fn(s)
    if n != s:
        open(p, "w").write(n)
        print("patched", rel)
    else:
        print("unchanged", rel)

def once(s, marker, old, new, count=1):
    if marker in s:
        return s
    assert s.count(old) >= 1, (old[:60])
    return s.replace(old, new, count)

# usb_descriptor.c: rename stock arrays under NETRF, append ours.
def desc(s):
    s = once(s, "NETRF_RENAME", '#include "usb_descriptor.h"\n',
             '#include "usb_descriptor.h"\n\n#ifdef NETRF /* NETRF_RENAME */\n'
             '#define usb_descriptor_device usb_descriptor_device_stock\n'
             '#define usb_descriptor_device_qualifier usb_descriptor_device_qualifier_stock\n'
             '#define usb_descriptor_configuration_full_speed usb_descriptor_configuration_full_speed_stock\n'
             '#define usb_descriptor_configuration_high_speed usb_descriptor_configuration_high_speed_stock\n'
             '#define usb_descriptor_strings usb_descriptor_strings_stock\n#endif\n')
    if "netrf_descriptors.inc" not in s:
        s += ('\n#ifdef NETRF\n#undef usb_descriptor_device\n#undef usb_descriptor_device_qualifier\n'
              '#undef usb_descriptor_configuration_full_speed\n#undef usb_descriptor_configuration_high_speed\n'
              '#undef usb_descriptor_strings\n#include "netrf_descriptors.inc"\n#endif\n')
    return s
edit("hackrf_usb/usb_descriptor.c", desc)

# usb_endpoint.c: two bulk IN transfers in flight (double-buffered NTBs).
edit("hackrf_usb/usb_endpoint.c", lambda s: once(s, "NETRF_BULK_IN_DEPTH",
     "static USB_DEFINE_QUEUE(usb_endpoint_bulk_in, 1);",
     "#ifdef NETRF /* NETRF_BULK_IN_DEPTH */\nstatic USB_DEFINE_QUEUE(usb_endpoint_bulk_in, 2);\n#else\n"
     "static USB_DEFINE_QUEUE(usb_endpoint_bulk_in, 1);\n#endif"))

def main(s):
    s = once(s, '#include "netrf.h"', '#include "selftest.h"\n', '#include "selftest.h"\n#ifdef NETRF\n#include "netrf.h"\n#endif\n')
    s = once(s, "netrf_standard_request,", "\t.standard = usb_standard_request,\n\t.class = 0,\n",
             "#ifdef NETRF\n\t.standard = netrf_standard_request,\n\t.class = netrf_class_request,\n#else\n"
             "\t.standard = usb_standard_request,\n\t.class = 0,\n#endif\n")
    # configuration changed hook: first statement of the callback body
    s = once(s, "netrf_usb_configuration_changed(device);",
             "void usb_configuration_changed(usb_device_t* const device)\n{\n",
             "void usb_configuration_changed(usb_device_t* const device)\n{\n#ifdef NETRF\n\tnetrf_usb_configuration_changed(device);\n#endif\n")
    s = once(s, "netrf_usb_init();", "\tusb_queue_init(&usb_endpoint_bulk_out_queue);\n",
             "\tusb_queue_init(&usb_endpoint_bulk_out_queue);\n#ifdef NETRF\n\tnetrf_usb_init();\n#endif\n")
    # main loop: NetRF owns the loop
    m = re.search(r"\n(\t)while \(true\) \{\n\t\ttransceiver_request_t request;", s)
    assert m or "NETRF_MAIN_LOOP" in s, "main loop not found"
    if "NETRF_MAIN_LOOP" not in s:
        s = s[:m.start()] + "\n#ifdef NETRF /* NETRF_MAIN_LOOP */\n\twhile (true) {\n\t\tnetrf_poll();\n\t}\n#endif\n" + s[m.start():]
    return s
edit("hackrf_usb/hackrf_usb.c", main)

def cm(s):
    return once(s, "NETRF", "if(BOARD STREQUAL \"HACKRF_ONE\" OR BOARD STREQUAL \"PRALINE\")\n",
                "if(NETRF)\n\tadd_definitions(-DNETRF)\n\tSET(SRC_M4 ${SRC_M4} netrf_usb.c netrf_net.c)\nendif()\n\n"
                "if(BOARD STREQUAL \"HACKRF_ONE\" OR BOARD STREQUAL \"PRALINE\")\n")
edit("hackrf_usb/CMakeLists.txt", cm)
