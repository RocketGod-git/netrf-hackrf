#!/usr/bin/env python3
"""NetRF: keep mode switches from flushing the bulk endpoints NetRF owns; remote reboot command; watchdog fed only
while the network is healthy. Usage: noflush.py <firmware dir> (idempotent)"""
import os, re, sys

fw = sys.argv[1]

def edit(rel, fn):
    p = os.path.join(fw, rel); s = open(p).read(); n = fn(s)
    if n != s:
        open(p, "w").write(n); print("patched", rel)
    else:
        print("unchanged", rel)

def xcvr(s):
    if "NETRF_NOFLUSH" in s:
        return s
    flush = "\tusb_endpoint_flush(&usb_endpoint_bulk_in);\n\tusb_endpoint_flush(&usb_endpoint_bulk_out);\n"
    n = s.count(flush)
    assert n >= 2, n
    # NetRF's NTB transfers live on these endpoints; a flush drops them and the network goes deaf.
    return s.replace(flush, "#ifndef NETRF /* NETRF_NOFLUSH */\n" + flush + "#endif\n")
edit("hackrf_usb/usb_api_transceiver.c", xcvr)

def usb(s):
    if "out_armed" in s:
        return s
    s = s.replace("static void arm_out(void)\n{\n", "static volatile bool out_armed;\nstatic void arm_out(void)\n{\n\tout_armed = true;\n", 1)
    s = s.replace("\tntb_out_len = bytes;\n\tntb_out_ready = true;\n", "\tntb_out_len = bytes;\n\tntb_out_ready = true;\n\tout_armed = false;\n", 1)
    # Feed only while the receive path is alive (armed, or a received NTB is waiting), or before the host
    # selected the data interface. A deaf network then reboots back to Mayhem by itself.
    s = s.replace("void netrf_poll(void)\n{\n\tnetrf_watchdog_feed();\n",
                  "void netrf_poll(void)\n{\n\tif (!netrf_link_up() || out_armed || ntb_out_ready) {\n\t\tnetrf_watchdog_feed();\n\t}\n", 1)
    return s
edit("hackrf_usb/netrf_usb.c", usb)

def net(s):
    if "case 'Z'" in s:
        return s
    a = "\tcase 'T': {"
    assert a in s
    return s.replace(a, "\tcase 'Z': // reboot (back to Mayhem when launched from its HackRF mode)\n"
                     "\t\tsend_udp(f + 6, sip, CTRL_PORT, sport, r, n);\n\t\tnetrf_reboot_now();\n\t\treturn;\n" + a, 1)
edit("hackrf_usb/netrf_net.c", net)
