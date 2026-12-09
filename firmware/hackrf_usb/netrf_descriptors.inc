/*
 * NetRF USB descriptors (CDC-NCM). Included at the end of usb_descriptor.c when NETRF is defined; the stock
 * arrays are renamed to *_stock above so these take their names. GPL v2 or later.
 */

#define NETRF_CFG_TOTAL 94
#define NETRF_INT_EP    0x83

uint8_t usb_descriptor_device_hackrf[] = {
	18, USB_DESCRIPTOR_TYPE_DEVICE,
	USB_WORD(0x0200),
	0xEF, 0x02, 0x01,              // Misc / Common / IAD
	USB_MAX_PACKET0,
	USB_WORD(USB_VENDOR_ID),
	USB_WORD(0x6089),
	USB_WORD(0x4E52),              // bcdDevice "NR": tells hosts this is the NetRF build
	0x01, 0x02, 0x04, 0x01,
};

uint8_t usb_descriptor_device_qualifier[] = {
	10, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER,
	USB_WORD(0x0200),
	0xEF, 0x02, 0x01,
	64, 0x01, 0x00,
};

#define NETRF_CONFIG(bulk_mps, int_interval)                                                          \
	9, USB_DESCRIPTOR_TYPE_CONFIGURATION, USB_WORD(NETRF_CFG_TOTAL), 0x02, 0x01, 0x03, 0x80, 250,      \
	/* IAD */                                                                                         \
	8, 0x0B, 0x00, 0x02, 0x02, 0x0D, 0x00, 0x00,                                                       \
	/* Interface 0: CDC NCM control */                                                                \
	9, USB_DESCRIPTOR_TYPE_INTERFACE, 0x00, 0x00, 0x01, 0x02, 0x0D, 0x00, 0x00,                       \
	5, 0x24, 0x00, USB_WORD(0x0110),               /* CDC header */                                   \
	5, 0x24, 0x06, 0x00, 0x01,                     /* union: master 0, slave 1 */                     \
	13, 0x24, 0x0F, 0x05, 0, 0, 0, 0, USB_WORD(1514), USB_WORD(0), 0, /* Ethernet: iMAC=5, MTU */     \
	6, 0x24, 0x1A, USB_WORD(0x0100), 0x00,         /* NCM 1.0, no optional requests */                \
	7, USB_DESCRIPTOR_TYPE_ENDPOINT, NETRF_INT_EP, 0x03, USB_WORD(16), int_interval,                 \
	/* Interface 1 alt 0: no endpoints */                                                             \
	9, USB_DESCRIPTOR_TYPE_INTERFACE, 0x01, 0x00, 0x00, 0x0A, 0x00, 0x01, 0x00,                       \
	/* Interface 1 alt 1: bulk data */                                                                \
	9, USB_DESCRIPTOR_TYPE_INTERFACE, 0x01, 0x01, 0x02, 0x0A, 0x00, 0x01, 0x00,                       \
	7, USB_DESCRIPTOR_TYPE_ENDPOINT, USB_BULK_IN_EP_ADDR, 0x02, USB_WORD(bulk_mps), 0x00,            \
	7, USB_DESCRIPTOR_TYPE_ENDPOINT, USB_BULK_OUT_EP_ADDR, 0x02, USB_WORD(bulk_mps), 0x00,           \
	0 /* TERMINATOR */

uint8_t usb_descriptor_configuration_full_speed[] = {NETRF_CONFIG(USB_MAX_PACKET_BULK_FS, 16)};
uint8_t usb_descriptor_configuration_high_speed[] = {NETRF_CONFIG(USB_MAX_PACKET_BULK_HS, 8)};

/* Host-side MAC for the NCM interface (the device itself uses 02:52:47:00:00:01). */
uint8_t usb_descriptor_string_netrf_mac[] = {
	26, USB_DESCRIPTOR_TYPE_STRING,
	'0', 0, '2', 0, '5', 0, '2', 0, '4', 0, '7', 0, '0', 0, '0', 0, '0', 0, '0', 0, '0', 0, '2', 0,
};

#ifdef IS_PRALINE
uint8_t* usb_descriptor_strings_praline[] = {
	usb_descriptor_string_languages,
	usb_descriptor_string_manufacturer,
	usb_descriptor_string_product_praline,
	usb_descriptor_string_config_description,
	usb_descriptor_string_serial_number,
	usb_descriptor_string_netrf_mac,
	0, // TERMINATOR
};
#endif
#ifdef IS_HACKRF_ONE
uint8_t* usb_descriptor_strings_hackrf_one[] = {
	usb_descriptor_string_languages,
	usb_descriptor_string_manufacturer,
	usb_descriptor_string_product_hackrf_one,
	usb_descriptor_string_config_description,
	usb_descriptor_string_serial_number,
	usb_descriptor_string_netrf_mac,
	0, // TERMINATOR
};
#endif
