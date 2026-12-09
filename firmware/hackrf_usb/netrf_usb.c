/*
 * NetRF USB function: CDC-NCM (Network Control Model) device side.
 * Spec: USB CDC NCM 1.0 (NTB16 only). Licensed under the GNU GPL v2 or later.
 *
 * Interfaces 1 (control) and 2 (data) of a composite device; interface 0 is the stock HackRF vendor interface.
 * Endpoints: 0x84 bulk IN (NTBs to host), 0x04 bulk OUT (NTBs from host), 0x83 interrupt IN (notifications).
 */

#include "netrf.h"

#include <string.h>

#include <usb.h>
#include <usb_queue.h>
#include <usb_request.h>
#include <usb_standard_request.h>
#include <usb_type.h>

#include "usb_device.h"
#include "usb_endpoint.h"

#include <delay.h>
#include <portapack.h>
#include <libopencm3/lpc43xx/usb.h>

#define NTB_OUT_MAX 2048u
#define NTB_IN_MAX  4096u
#define NTB_MAX_DGRAMS 12u
#define NTH16_SIG 0x484D434Eu // "NCMH"
#define NDP16_SIG0 0x304D434Eu // "NCM0" (no CRC)
#define NDP16_SIG1 0x314D434Eu // "NCM1" (CRC appended, we ignore the CRC)

netrf_stats_t netrf_stats;
extern volatile uint64_t systick_counter;

/* Which face the HackRF shows: false = stock HackRF (vendor interface), true = USB Ethernet (NCM). */
bool netrf_personality_ncm;

/* Interrupt endpoint for NCM notifications. */
usb_endpoint_t usb_endpoint_int_in = {
	.address = 0x83,
	.device = &usb_device,
	.in = &usb_endpoint_int_in,
	.out = 0,
	.setup_complete = 0,
	.transfer_complete = usb_queue_transfer_complete};
USB_DEFINE_QUEUE(usb_endpoint_int_in, 2);

/* NCM data endpoints (the stock 0x81 / 0x02 stay with libhackrf). */
usb_endpoint_t usb_endpoint_ncm_in = {
	.address = NETRF_NCM_IN_EP,
	.device = &usb_device,
	.in = &usb_endpoint_ncm_in,
	.out = 0,
	.setup_complete = 0,
	.transfer_complete = usb_queue_transfer_complete};
USB_DEFINE_QUEUE(usb_endpoint_ncm_in, 2);

usb_endpoint_t usb_endpoint_ncm_out = {
	.address = NETRF_NCM_OUT_EP,
	.device = &usb_device,
	.in = 0,
	.out = &usb_endpoint_ncm_out,
	.setup_complete = 0,
	.transfer_complete = usb_queue_transfer_complete};
USB_DEFINE_QUEUE(usb_endpoint_ncm_out, 1);

/* RAM placement (RAM_MODE build launched by Mayhem): usb_bulk_buffer, the RX sample ring the GPDMA writes,
 * sits at 0x10010000 and the image fills 0x10000000 upward, so the two IN buffers live in the M0 core's RAM
 * (0x20000000, 28 KB) right after its 876-byte program, which uses no data and almost no stack. The small
 * OUT buffer stays in .bss. */
#define NETRF_NTB_IN_RAM 0x20001000u /* NETRF_M0_RAM */
static uint8_t ntb_out_buf[NTB_OUT_MAX] ATTR_ALIGNED(4);
#define ntb_in_buf ((uint8_t(*)[NTB_IN_MAX]) NETRF_NTB_IN_RAM)
static volatile uint32_t ntb_out_len;
static volatile bool ntb_out_ready;
static volatile bool out_armed;
static volatile bool ntb_in_busy[2];
static volatile uint8_t data_alt;
static uint32_t ntb_in_limit = NTB_IN_MAX;
static uint16_t ntb_in_seq;

/* NTB being assembled. */
static uint8_t build_idx;
static uint32_t build_pos;           // next free byte
static uint16_t dg_index[NTB_MAX_DGRAMS];
static uint16_t dg_len[NTB_MAX_DGRAMS];
static uint8_t dg_count;
static bool build_open;
static uint8_t* pending_frame;

static uint8_t class_in_buf[32] ATTR_ALIGNED(4);
static uint8_t class_out_buf[16] ATTR_ALIGNED(4);
static uint8_t notify_speed[16] ATTR_ALIGNED(4);
static uint8_t notify_conn[8] ATTR_ALIGNED(4);

static inline void put16(uint8_t* p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static inline void put32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static inline uint16_t get16(const uint8_t* p) { return p[0] | (p[1] << 8); }
static inline uint32_t get32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t) p[3] << 24); }
static inline uint32_t align4(uint32_t v) { return (v + 3u) & ~3u; }

bool netrf_link_up(void) { return data_alt == 1; }

/* ---- Bulk OUT ---- */

static void ntb_out_complete(void* user_data, unsigned int bytes)
{
	(void) user_data;
	ntb_out_len = bytes;
	ntb_out_ready = true;
	out_armed = false;
}

static void arm_out(void)
{
	out_armed = true;
	usb_transfer_schedule(&usb_endpoint_ncm_out, ntb_out_buf, NTB_OUT_MAX, ntb_out_complete, NULL);
}

static void parse_ntb_out(const uint8_t* b, uint32_t len)
{
	if (len < 12 || get32(b) != NTH16_SIG || get16(b + 4) != 12) { netrf_stats.ntb_out_bad++; return; }
	uint32_t block = get16(b + 8);
	if (block == 0 || block > len) block = len;
	uint32_t ndp = get16(b + 10);
	int guard = 8;
	while (ndp != 0 && guard-- > 0) {
		if (ndp + 8 > block) { netrf_stats.ntb_out_bad++; return; }
		uint32_t sig = get32(b + ndp);
		if (sig != NDP16_SIG0 && sig != NDP16_SIG1) { netrf_stats.ntb_out_bad++; return; }
		uint32_t ndp_len = get16(b + ndp + 4);
		uint32_t next = get16(b + ndp + 6);
		if (ndp_len < 16 || ndp + ndp_len > block) { netrf_stats.ntb_out_bad++; return; }
		for (uint32_t e = ndp + 8; e + 4 <= ndp + ndp_len; e += 4) {
			uint32_t di = get16(b + e), dl = get16(b + e + 2);
			if (di == 0 || dl == 0) break;
			if (di + dl > block) { netrf_stats.ntb_out_bad++; break; }
			netrf_stats.frames_in++;
			netrf_net_rx(b + di, dl);
		}
		ndp = next;
	}
}

/* ---- Bulk IN: NTB assembly ---- */

static void ntb_in_complete(void* user_data, unsigned int bytes)
{
	(void) bytes;
	ntb_in_busy[(uint32_t) user_data] = false;
}

static bool open_build(void)
{
	if (build_open) return true;
	for (uint8_t i = 0; i < 2; i++) {
		uint8_t idx = (build_idx + i) & 1;
		if (!ntb_in_busy[idx]) {
			build_idx = idx;
			build_pos = 12;
			dg_count = 0;
			build_open = true;
			return true;
		}
	}
	return false;
}

/* Bytes the NDP needs for n datagrams (entries + zero terminator), plus 4 bytes of slack for the
 * short-packet pad. */
static inline uint32_t ndp_bytes(uint32_t n) { return 8u + 4u * (n + 1u) + 4u; }

size_t netrf_tx_room(void)
{
	if (!netrf_link_up() || !open_build() || dg_count >= NTB_MAX_DGRAMS) return 0;
	uint32_t start = align4(build_pos);
	uint32_t need = align4(start) + ndp_bytes(dg_count + 1);
	uint32_t limit = ntb_in_limit < NTB_IN_MAX ? ntb_in_limit : NTB_IN_MAX;
	return need >= limit ? 0 : limit - need - 4;
}

uint8_t* netrf_tx_alloc(size_t max_len)
{
	if (!netrf_link_up()) return NULL;
	if (!open_build()) { netrf_stats.tx_full++; return NULL; }
	if (netrf_tx_room() < max_len) {
		netrf_tx_flush();
		if (!open_build() || netrf_tx_room() < max_len) { netrf_stats.tx_full++; return NULL; }
	}
	build_pos = align4(build_pos);
	pending_frame = &ntb_in_buf[build_idx][build_pos];
	return pending_frame;
}

void netrf_tx_commit(size_t len)
{
	if (!pending_frame || len == 0) { pending_frame = NULL; return; }
	if (len < 60) { // pad runt frames to the Ethernet minimum
		memset(pending_frame + len, 0, 60 - len);
		len = 60;
	}
	dg_index[dg_count] = build_pos;
	dg_len[dg_count] = len;
	dg_count++;
	build_pos += len;
	pending_frame = NULL;
	netrf_stats.frames_out++;
	if (dg_count >= NTB_MAX_DGRAMS) netrf_tx_flush();
}

void netrf_tx_flush(void)
{
	if (!build_open || dg_count == 0) return;
	uint8_t* b = ntb_in_buf[build_idx];
	uint32_t ndp = align4(build_pos);
	uint32_t ndp_len = 8u + 4u * (dg_count + 1u);
	put32(b + ndp, NDP16_SIG0);
	put16(b + ndp + 4, ndp_len);
	put16(b + ndp + 6, 0);
	for (uint8_t i = 0; i < dg_count; i++) {
		put16(b + ndp + 8 + 4 * i, dg_index[i]);
		put16(b + ndp + 10 + 4 * i, dg_len[i]);
	}
	put16(b + ndp + 8 + 4 * dg_count, 0);
	put16(b + ndp + 10 + 4 * dg_count, 0);
	uint32_t block = ndp + ndp_len;
	// Never end exactly on a 512-byte boundary: the host would wait for a zero-length packet.
	if ((block % 512u) == 0) { memset(b + block, 0, 4); block += 4; }
	put32(b, NTH16_SIG);
	put16(b + 4, 12);
	put16(b + 6, ntb_in_seq++);
	put16(b + 8, block);
	put16(b + 10, ndp);
	ntb_in_busy[build_idx] = true;
	build_open = false;
	netrf_stats.ntb_in++;
	usb_transfer_schedule(&usb_endpoint_ncm_in, b, block, ntb_in_complete, (void*) (uint32_t) build_idx);
	build_idx ^= 1;
}

/* ---- Interface / configuration handling ---- */

static void send_link_notifications(void)
{
	// Speed first, then connection (the order Linux and macOS NCM hosts expect).
	notify_speed[0] = 0xA1; notify_speed[1] = 0x2A;
	put16(notify_speed + 2, 0); put16(notify_speed + 4, 0); put16(notify_speed + 6, 8);
	put32(notify_speed + 8, 480000000u); put32(notify_speed + 12, 480000000u);
	notify_conn[0] = 0xA1; notify_conn[1] = 0x00;
	put16(notify_conn + 2, 1); put16(notify_conn + 4, 0); put16(notify_conn + 6, 0);
	usb_transfer_schedule(&usb_endpoint_int_in, notify_speed, sizeof notify_speed, NULL, NULL);
	usb_transfer_schedule(&usb_endpoint_int_in, notify_conn, sizeof notify_conn, NULL, NULL);
}

static void set_data_alt(uint8_t alt)
{
	NETRF_CRUMB(10);
	netrf_stats.alt_sets++;
	if (alt == 1) {
		usb_endpoint_init(&usb_endpoint_ncm_in, false);
		usb_endpoint_init(&usb_endpoint_ncm_out, false);
		ntb_in_busy[0] = ntb_in_busy[1] = false;
		build_open = false;
		ntb_out_ready = false;
		data_alt = 1;
		arm_out();
		send_link_notifications();
		netrf_net_link_changed(true);
	} else {
		data_alt = 0;
		usb_endpoint_disable(&usb_endpoint_ncm_in);
		usb_endpoint_disable(&usb_endpoint_ncm_out);
		usb_queue_flush_endpoint(&usb_endpoint_ncm_in);
		usb_queue_flush_endpoint(&usb_endpoint_ncm_out);
		ntb_in_busy[0] = ntb_in_busy[1] = false;
		build_open = false;
		netrf_net_link_changed(false);
	}
}

/* ---- Host fingerprint log: every control SETUP (and a marker per bus reset) with a 10 ms timestamp, in a
 * ring at 0x1000F000 that survives the reset back into Mayhem (read it with Mayhem's read_memory). ---- */
#define NETRF_PROBE_RAM ((volatile uint32_t*) 0x1000F000u)
#define NETRF_PROBE_N 300u
void netrf_probe_clear(void)
{
	NETRF_PROBE_RAM[0] = 0x3150524Eu; /* NRP1 */
	NETRF_PROBE_RAM[1] = 0;
}
static void probe_put(uint32_t a, uint32_t b)
{
	if (NETRF_PROBE_RAM[0] != 0x3150524Eu) netrf_probe_clear();
	const uint32_t n = NETRF_PROBE_RAM[1];
	volatile uint32_t* e = NETRF_PROBE_RAM + 2 + (n % NETRF_PROBE_N) * 3;
	e[0] = (uint32_t) systick_counter;
	e[1] = a;
	e[2] = b;
	NETRF_PROBE_RAM[1] = n + 1;
}
/* ---- Host detection. Measured 2026-12-09 with the probe log:
 *   macOS:  ... SET_CONFIGURATION, then GET_DESCRIPTOR string 0 (language list) about 10 ms later.
 *   iPhone: the same enumeration, then nothing at all (31 s observed).
 *   Linux and Windows ask for string 0 before SET_CONFIGURATION.
 * So: configured with no string-0 and no vendor request for 1.5 s = an iPhone, switch to NCM. In NCM, a string-0
 * request after SET_CONFIGURATION = a computer, switch back to stock. A few switches per boot at most. ---- */
static void probe_put(uint32_t a, uint32_t b);
static volatile bool det_configured;
static volatile bool det_computer;
static volatile uint64_t det_config_tick;
static uint8_t det_switches;

static void det_setup(const uint8_t* s)
{
	const uint16_t wvalue = s[2] | (s[3] << 8);
	if ((s[0] & 0x60) == 0x40) {
		det_computer = true; /* a vendor request: libhackrf is talking */
	} else if (s[0] == 0x80 && s[1] == 6 && wvalue == 0x0300) {
		det_computer = true; /* language list */
	} else if (s[0] == 0x00 && s[1] == 9 && wvalue != 0) {
		det_configured = true;
		det_config_tick = systick_counter;
	}
}

extern usb_configuration_t usb_configuration_high_speed;
extern usb_configuration_t usb_configuration_full_speed;
extern uint8_t usb_descriptor_device_hackrf[], usb_descriptor_device_qualifier[];
extern uint8_t usb_descriptor_configuration_high_speed[], usb_descriptor_configuration_full_speed[];
extern uint8_t* usb_descriptor_strings_praline[];
extern uint8_t netrf_ncm_device_descriptor[], netrf_ncm_qualifier_descriptor[], netrf_ncm_config_hs[], netrf_ncm_config_fs[];
extern uint8_t* netrf_ncm_strings[];

/* Drop off the bus, swap descriptors, come back: the host sees an unplug and a fresh device. */
static void netrf_set_personality(const bool ncm)
{
	USB0_USBCMD_D &= ~USB0_USBCMD_D_RS;
	delay_ms(300);
	netrf_personality_ncm = ncm;
	*(const uint8_t**) &usb_device.descriptor = ncm ? netrf_ncm_device_descriptor : usb_descriptor_device_hackrf;
	*(const uint8_t**) &usb_device.qualifier_descriptor = ncm ? netrf_ncm_qualifier_descriptor : usb_descriptor_device_qualifier;
	usb_device.descriptor_strings = ncm ? netrf_ncm_strings : usb_descriptor_strings_praline;
	*(const uint8_t**) &usb_configuration_high_speed.descriptor = ncm ? netrf_ncm_config_hs : usb_descriptor_configuration_high_speed;
	*(const uint8_t**) &usb_configuration_full_speed.descriptor = ncm ? netrf_ncm_config_fs : usb_descriptor_configuration_full_speed;
	det_configured = false;
	det_computer = false;
	det_switches++;
	probe_put(0xDDDDDDDDu, ncm ? 1 : 0);
	USB0_USBCMD_D |= USB0_USBCMD_D_RS;
}

/* For the screen: 0 nothing configured us yet, 1 deciding, 2 a computer, 3 an iPhone (network personality). */
uint8_t netrf_host_kind(void)
{
	if (netrf_personality_ncm) {
		return 3;
	}
	if (det_computer) {
		return 2;
	}
	return det_configured ? 1 : 0;
}

static void netrf_detect_poll(void)
{
	if (!det_configured || det_switches >= 6) {
		return;
	}
	const uint64_t age = systick_counter - det_config_tick;
	if (!netrf_personality_ncm && !det_computer && age > 150) {
		netrf_set_personality(true);
	} else if (netrf_personality_ncm && det_computer && age > 5) {
		netrf_set_personality(false);
	}
}

void netrf_probe_setup(const uint8_t* s)
{
	det_setup(s);
	probe_put(s[0] | (s[1] << 8) | (s[2] << 16) | ((uint32_t) s[3] << 24), s[4] | (s[5] << 8) | (s[6] << 16) | ((uint32_t) s[7] << 24));
}
void netrf_probe_boot(void)
{
	probe_put(0xEEEEEEEEu, 0);
}
void netrf_probe_note(uint32_t tag, uint32_t value)
{
	probe_put(tag, value);
}

/* Vendor requests for the bench: 0xF0 reads memory (wIndex:wValue = address, wLength bytes), 0xF1 reboots
 * back into Mayhem. Everything else goes to the stock handler. */
usb_request_status_t netrf_vendor_request(usb_endpoint_t* const endpoint, const usb_transfer_stage_t stage)
{
	if (endpoint->setup.request == 0xF0) {
		if (stage == USB_TRANSFER_STAGE_SETUP) {
			const uint32_t addr = endpoint->setup.value | ((uint32_t) endpoint->setup.index << 16);
			uint32_t n = endpoint->setup.length;
			if (n > 512) n = 512;
			usb_transfer_schedule_block(endpoint->in, (void*) addr, n, NULL, NULL);
			usb_transfer_schedule_ack(endpoint->out);
		}
		return USB_REQUEST_STATUS_OK;
	}
	if (endpoint->setup.request == 0xF2) { /* one screen row, wValue = y */
		if (stage == USB_TRANSFER_STAGE_SETUP) {
			extern uint32_t netrf_lcd_read_row(const uint16_t y, uint8_t* out);
			static uint8_t row[720] ATTR_ALIGNED(4);
			uint32_t n = portapack_present() ? netrf_lcd_read_row(endpoint->setup.value, row) : 0;
			if (n > endpoint->setup.length) n = endpoint->setup.length;
			usb_transfer_schedule_block(endpoint->in, row, n, NULL, NULL);
			usb_transfer_schedule_ack(endpoint->out);
		}
		return USB_REQUEST_STATUS_OK;
	}
	if (endpoint->setup.request == 0xF1) {
		if (stage == USB_TRANSFER_STAGE_SETUP) {
			usb_transfer_schedule_ack(endpoint->in);
		} else if (stage == USB_TRANSFER_STAGE_STATUS) {
			netrf_reboot_now();
		}
		return USB_REQUEST_STATUS_OK;
	}
	return usb_vendor_request(endpoint, stage);
}

void netrf_probe_reset(void)
{
	det_configured = false;
	det_computer = false;
	probe_put(0xFFFFFFFFu, 0xFFFFFFFFu);
}
uint32_t netrf_probe_count(void)
{
	return NETRF_PROBE_RAM[0] == 0x3150524Eu ? NETRF_PROBE_RAM[1] : 0;
}

void netrf_usb_init(void)
{
	usb_queue_init(&usb_endpoint_int_in_queue);
	usb_queue_init(&usb_endpoint_ncm_in_queue);
	usb_queue_init(&usb_endpoint_ncm_out_queue);
}

void netrf_usb_configuration_changed(usb_device_t* const device)
{
	NETRF_CRUMB(9);
	data_alt = 0;
	build_open = false;
	ntb_in_busy[0] = ntb_in_busy[1] = false;
	if (device->configuration && device->configuration->number == 1) {
		usb_endpoint_init(&usb_endpoint_int_in, false);
	}
	netrf_net_link_changed(false);
}

usb_request_status_t netrf_standard_request(usb_endpoint_t* const endpoint, const usb_transfer_stage_t stage)
{
	if (endpoint->setup.request == USB_STANDARD_REQUEST_SET_INTERFACE) {
		if (stage == USB_TRANSFER_STAGE_SETUP) {
			const uint8_t iface = endpoint->setup.index_l;
			const uint8_t alt = endpoint->setup.value_l;
			if (netrf_personality_ncm && iface == 1 && alt <= 1) {
				set_data_alt(alt);
			} else if (alt != 0) {
				return USB_REQUEST_STATUS_STALL;
			}
			usb_transfer_schedule_ack(endpoint->in);
		}
		return USB_REQUEST_STATUS_OK;
	}
	if (endpoint->setup.request == USB_STANDARD_REQUEST_GET_INTERFACE) {
		if (stage == USB_TRANSFER_STAGE_SETUP) {
			endpoint->buffer[0] = (netrf_personality_ncm && endpoint->setup.index_l == 1) ? data_alt : 0;
			usb_transfer_schedule_block(endpoint->in, &endpoint->buffer, 1, NULL, NULL);
			usb_transfer_schedule_ack(endpoint->out);
		}
		return USB_REQUEST_STATUS_OK;
	}
	return usb_standard_request(endpoint, stage);
}

/* NCM class requests (interface 0). */
usb_request_status_t netrf_class_request(usb_endpoint_t* const endpoint, const usb_transfer_stage_t stage)
{
	const uint8_t req = endpoint->setup.request;
	const bool dir_in = (endpoint->setup.request_type & 0x80) != 0;
	const uint16_t wlen = endpoint->setup.length;

	if (stage == USB_TRANSFER_STAGE_SETUP) {
		if (dir_in) {
			uint32_t n = 0;
			memset(class_in_buf, 0, sizeof class_in_buf);
			switch (req) {
			case 0x80: // GET_NTB_PARAMETERS
				put16(class_in_buf + 0, 28);
				put16(class_in_buf + 2, 0x0001); // NTB16 only
				put32(class_in_buf + 4, NTB_IN_MAX);
				put16(class_in_buf + 8, 4);      // wNdpInDivisor
				put16(class_in_buf + 10, 0);     // wNdpInPayloadRemainder
				put16(class_in_buf + 12, 4);     // wNdpInAlignment
				put16(class_in_buf + 14, 0);
				put32(class_in_buf + 16, NTB_OUT_MAX);
				put16(class_in_buf + 20, 4);     // wNdpOutDivisor
				put16(class_in_buf + 22, 0);
				put16(class_in_buf + 24, 4);     // wNdpOutAlignment
				put16(class_in_buf + 26, 0);     // wNtbOutMaxDatagrams: no limit
				n = 28;
				break;
			case 0x83: n = 2; break;                                 // GET_NTB_FORMAT: NTB16
			case 0x85: put32(class_in_buf, ntb_in_limit); n = 4; break; // GET_NTB_INPUT_SIZE
			case 0x87: put16(class_in_buf, 1514); n = 2; break;      // GET_MAX_DATAGRAM_SIZE
			case 0x89: n = 2; break;                                 // GET_CRC_MODE: off
			default: return USB_REQUEST_STATUS_STALL;
			}
			if (n > wlen) n = wlen;
			usb_transfer_schedule_block(endpoint->in, class_in_buf, n, NULL, NULL);
			usb_transfer_schedule_ack(endpoint->out);
			return USB_REQUEST_STATUS_OK;
		}
		if (wlen > 0) {
			uint32_t n = wlen > sizeof class_out_buf ? sizeof class_out_buf : wlen;
			usb_transfer_schedule_block(endpoint->out, class_out_buf, n, NULL, NULL);
			return USB_REQUEST_STATUS_OK;
		}
		// No-data requests: SET_ETHERNET_PACKET_FILTER (0x43), SET_NTB_FORMAT (0x84), SET_CRC_MODE (0x8A)...
		usb_transfer_schedule_ack(endpoint->in);
		return USB_REQUEST_STATUS_OK;
	}
	if (stage == USB_TRANSFER_STAGE_DATA && !dir_in) {
		if (req == 0x86) { // SET_NTB_INPUT_SIZE
			uint32_t v = get32(class_out_buf);
			if (v >= 2048) ntb_in_limit = v;
			netrf_stats.ntb_in_size = v;
		}
		usb_transfer_schedule_ack(endpoint->in);
	}
	return USB_REQUEST_STATUS_OK;
}

void netrf_poll(void)
{
	if (!netrf_link_up() || out_armed || ntb_out_ready) {
		netrf_watchdog_feed();
	}
	if (ntb_out_ready) {
		netrf_stats.ntb_out++;
		parse_ntb_out(ntb_out_buf, ntb_out_len);
		ntb_out_ready = false;
		if (netrf_link_up()) arm_out();
	}
	netrf_net_poll();
	netrf_detect_poll();
	netrf_ui_tick();
}

/* ---- Watchdog self-reboot (dev loop: a hang or fault returns to Mayhem with no button) ---- */
#define WWDT_MOD  (*(volatile uint32_t*) 0x40080000u)
#define WWDT_TC   (*(volatile uint32_t*) 0x40080004u)
#define WWDT_FEED (*(volatile uint32_t*) 0x40080008u)
static inline void wwdt_feed_seq(void)
{
	__asm__ volatile("cpsid i");
	WWDT_FEED = 0xAA;
	WWDT_FEED = 0x55;
	__asm__ volatile("cpsie i");
}
void netrf_watchdog_start(void)
{
	WWDT_TC = 0x00FFFFFFu; /* IRC/4 = 3 MHz: about 5.6 s */
	WWDT_MOD = 0x3; /* WDEN | WDRESET */
	wwdt_feed_seq();
}
void netrf_watchdog_feed(void)
{
	if (WWDT_MOD & 1u) wwdt_feed_seq();
}
void netrf_reboot_now(void)
{
	WWDT_TC = 0xFFu;
	WWDT_MOD = 0x3;
	WWDT_FEED = 0xAA;
	WWDT_FEED = 0x55;
	while (1) {}
}
