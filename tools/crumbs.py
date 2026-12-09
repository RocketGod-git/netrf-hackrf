#!/usr/bin/env python3
"""Adds NetRF boot breadcrumbs to the Mayhem HackRF fork (idempotent). Usage: crumbs.py <firmware dir>
Crumbs live at 0x1000FF00 (top of local SRAM bank 0, above the 56 KB RAM image, untouched by .bss/stack):
  [0] 'NRF1' magic  [1] last stage  [2] bitmask of stages reached
  [3] 0xDEADxxxx on a fault  [4] stacked PC  [5] stacked LR  [6] CFSR  [7] HFSR"""
import os, re, sys

fw = sys.argv[1]
p = os.path.join(fw, "hackrf_usb/netrf.h")
s = open(p).read()
if "NETRF_CRUMB" not in s:
    s += ("\n/* Boot breadcrumbs, readable after a reset (e.g. with Mayhem's read_memory). */\n"
          "#define NETRF_CRUMB_BASE ((volatile uint32_t*) 0x1000FF00)\n"
          "#define NETRF_CRUMB(n) do { NETRF_CRUMB_BASE[0] = 0x3146524Eu; NETRF_CRUMB_BASE[1] = (n); "
          "NETRF_CRUMB_BASE[2] |= (1u << (n)); } while (0)\n")
    open(p, "w").write(s)

p = os.path.join(fw, "hackrf_usb/hackrf_usb.c")
s = open(p).read()
if "NETRF_CRUMB(1)" not in s:
    steps = [
        ("int main(void)\n{\n", "int main(void)\n{\n#ifdef NETRF\n\tNETRF_CRUMB_BASE[2] = 0;\n\tNETRF_CRUMB_BASE[3] = 0;\n\tNETRF_CRUMB(1);\n#endif\n", 1),
        ("\tpins_setup();\n", None, 2),
        ("\tcpu_clock_init();\n", None, 3),
        ("\t\tfpga_sgpio_selftest();\n", None, 5),
        ("\tusb_device_init(", "BEFORE", 6),
        ("\tusb_run(&usb_device);\n", None, 7),
    ]
    for anchor, repl, n in steps:
        assert anchor in s, anchor
        crumb = f"#ifdef NETRF\n\tNETRF_CRUMB({n});\n#endif\n"
        if repl is None:
            s = s.replace(anchor, anchor + crumb, 1)
        elif repl == "BEFORE":
            s = s.replace(anchor, crumb + anchor, 1)
        else:
            s = s.replace(anchor, repl, 1)
    # fpga image load done (stage 4): right after the RAM_MODE load call
    a = "\t\tfpga_image_load_for_pp(0);\n"
    assert a in s
    s = s.replace(a, a + "#ifdef NETRF\n\t\tNETRF_CRUMB(4);\n#endif\n", 1)
    # main loop reached (stage 8): first statement of while(true)
    m = re.search(r"\n\twhile \(true\) \{\n", s[s.index("usb_run(&usb_device);"):])
    assert m
    i = s.index("usb_run(&usb_device);") + m.end()
    s = s[:i] + "#ifdef NETRF\n\t\tNETRF_CRUMB(8);\n#endif\n" + s[i:]
    open(p, "w").write(s)

p = os.path.join(fw, "hackrf_usb/netrf_usb.c")
s = open(p).read()
if "NETRF_CRUMB(9)" not in s:
    a = "void netrf_usb_configuration_changed(usb_device_t* const device)\n{\n"
    s = s.replace(a, a + "\tNETRF_CRUMB(9);\n", 1)
    a = "static void set_data_alt(uint8_t alt)\n{\n"
    s = s.replace(a, a + "\tNETRF_CRUMB(10);\n", 1)
    open(p, "w").write(s)

p = os.path.join(fw, "common/fault_handler.c")
s = open(p).read()
if "NETRF fault crumbs" not in s:
    a = "\thard_fault_stack_pt = (hard_fault_stack_t*) args;\n"
    assert a in s
    s = s.replace(a, a + "#ifdef NETRF /* NETRF fault crumbs */\n"
                  "\t{\n\t\tvolatile uint32_t* c = (volatile uint32_t*) 0x1000FF00;\n"
                  "\t\tc[3] = 0xDEAD0001u; c[4] = args[6]; c[5] = args[5];\n"
                  "\t\tc[6] = *(volatile uint32_t*) 0xE000ED28; c[7] = *(volatile uint32_t*) 0xE000ED2C;\n\t}\n#endif\n", 1)
    open(p, "w").write(s)
print("crumbs applied")
