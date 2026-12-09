/*
 * NetRF USB descriptors for the network personality. Included at the end of usb_descriptor.c when NETRF is
 * defined; the stock descriptors above it stay exactly as they are and are what the HackRF shows first.
 * GPL v2 or later.
 *
 * HackRF mode starts as a stock HackRF (vendor interface, libhackrf, every tool works). When the host looks like
 * an iPhone (see netrf_usb.c), the firmware reconnects with these: a CDC-NCM (USB Ethernet) function only, which
 * iOS drives with its built-in driver. A computer that shows up later flips it back to stock.
 */

#define NETRF_NCM_CFG_TOTAL 94

uint8_t netrf_ncm_device_descriptor[] = {
	18, USB_DESCRIPTOR_TYPE_DEVICE,
	USB_WORD(0x0200),
	0xEF, 0x02, 0x01,              // Misc / Common / IAD
	USB_MAX_PACKET0,
	USB_WORD(USB_VENDOR_ID),
	USB_WORD(0x6089),
	USB_WORD(USB_API_VERSION),
	0x01, 0x02, 0x04, 0x01,
};

uint8_t netrf_ncm_qualifier_descriptor[] = {
	10, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER,
	USB_WORD(0x0200),
	0xEF, 0x02, 0x01,
	64, 0x01, 0x00,
};

#define NETRF_NCM_CONFIG(bulk_mps, int_interval)                                                      \
	9, USB_DESCRIPTOR_TYPE_CONFIGURATION, USB_WORD(NETRF_NCM_CFG_TOTAL), 0x02, 0x01, 0x03, 0x80, 250,  \
	/* IAD */                                                                                         \
	8, 0x0B, 0x00, 0x02, 0x02, 0x0D, 0x00, 0x00,                                                       \
	/* Interface 0: CDC NCM control */                                                                \
	9, USB_DESCRIPTOR_TYPE_INTERFACE, 0x00, 0x00, 0x01, 0x02, 0x0D, 0x00, 0x00,                       \
	5, 0x24, 0x00, USB_WORD(0x0110),               /* CDC header */                                   \
	5, 0x24, 0x06, 0x00, 0x01,                     /* union: master 0, slave 1 */                     \
	13, 0x24, 0x0F, 0x05, 0, 0, 0, 0, USB_WORD(1514), USB_WORD(0), 0, /* Ethernet: iMAC=5, MTU */     \
	6, 0x24, 0x1A, USB_WORD(0x0100), 0x00,         /* NCM 1.0, no optional requests */                \
	7, USB_DESCRIPTOR_TYPE_ENDPOINT, 0x83, 0x03, USB_WORD(16), int_interval,                         \
	/* Interface 1 alt 0: no endpoints */                                                             \
	9, USB_DESCRIPTOR_TYPE_INTERFACE, 0x01, 0x00, 0x00, 0x0A, 0x00, 0x01, 0x00,                       \
	/* Interface 1 alt 1: bulk data */                                                                \
	9, USB_DESCRIPTOR_TYPE_INTERFACE, 0x01, 0x01, 0x02, 0x0A, 0x00, 0x01, 0x00,                       \
	7, USB_DESCRIPTOR_TYPE_ENDPOINT, 0x84, 0x02, USB_WORD(bulk_mps), 0x00,                           \
	7, USB_DESCRIPTOR_TYPE_ENDPOINT, 0x04, 0x02, USB_WORD(bulk_mps), 0x00,                           \
	0 /* TERMINATOR */

uint8_t netrf_ncm_config_fs[] = {NETRF_NCM_CONFIG(USB_MAX_PACKET_BULK_FS, 16)};
uint8_t netrf_ncm_config_hs[] = {NETRF_NCM_CONFIG(USB_MAX_PACKET_BULK_HS, 8)};

/* Host-side MAC for the NCM interface (the device itself uses 02:52:47:00:00:01). */
uint8_t usb_descriptor_string_netrf_mac[] = {
	26, USB_DESCRIPTOR_TYPE_STRING,
	'0', 0, '2', 0, '5', 0, '2', 0, '4', 0, '7', 0, '0', 0, '0', 0, '0', 0, '0', 0, '0', 0, '2', 0,
};

uint8_t* netrf_ncm_strings[] = {
	usb_descriptor_string_languages,
	usb_descriptor_string_manufacturer,
#ifdef IS_PRALINE
	usb_descriptor_string_product_praline,
#else
	usb_descriptor_string_product_hackrf_one,
#endif
	usb_descriptor_string_config_description,
	usb_descriptor_string_serial_number,
	usb_descriptor_string_netrf_mac,
	0, // TERMINATOR
};
