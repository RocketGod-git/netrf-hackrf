/*
 * NetRF panel for the PortaPack screen in HackRF mode. Included at the end of ui_portapack.c when NETRF is
 * defined, so it shares the stock font and drawing helpers. The stock HackRF-mode screen (frequency, radio
 * path, gains, sample rate, clock) stays exactly as it is; this adds the RocketGod logo and a live status
 * column in the free space on the right. Only changed characters are redrawn, so streaming is not disturbed.
 *
 * GPL v2 or later, like the rest of the HackRF firmware.
 */

#include "../hackrf_usb/netrf.h"
#include "../hackrf_usb/usb_api_transceiver.h"

#include "../hackrf_usb/netrf_logo.inc"
#include <m0_state.h>

extern volatile uint64_t systick_counter; /* 10 ms ticks (usb_api_transceiver.c) */

#define NETRF_COL_X    148
#define NETRF_COL_CHARS 7
#define NETRF_LINES    8

static char netrf_ui_last[NETRF_LINES][NETRF_COL_CHARS];
static uint64_t netrf_ui_next;
static uint32_t netrf_ui_last_pk;
static uint64_t netrf_ui_last_tick;
static uint32_t netrf_ui_last_m4;

static const ui_color_t netrf_bone = {0xFFBC};    /* warm white */
static const ui_color_t netrf_cyan = {0x07FF};
static const ui_color_t netrf_magenta = {0xF81F};
static const ui_color_t netrf_green = {0x07E8};
static const ui_color_t netrf_gray = {0x8410};
static const ui_color_t netrf_amber = {0xFD20};

static void netrf_ui_text(const int x, const int y, const char* s, const ui_color_t fg)
{
	ui_point_t p = {x, y};
	while (*s) {
		const ui_bitmap_t glyph = portapack_font_glyph(&font_fixed_8x16, *s++);
		portapack_draw_bitmap(p, glyph, fg, color_background);
		p.x += glyph.size.width;
	}
}

/* One status line: redraw only the characters that changed (and all of them when the color changes). */
static void netrf_ui_line(const int line, const char* s, const ui_color_t fg)
{
	static ui_color_t last_fg[NETRF_LINES];
	char pad[NETRF_COL_CHARS];
	size_t i = 0;
	for (; i < NETRF_COL_CHARS && s[i]; i++) {
		pad[i] = s[i];
	}
	for (; i < NETRF_COL_CHARS; i++) {
		pad[i] = ' ';
	}
	const bool recolor = last_fg[line].v != fg.v;
	ui_point_t p = {NETRF_COL_X, 134 + line * 18};
	for (i = 0; i < NETRF_COL_CHARS; i++) {
		if (recolor || pad[i] != netrf_ui_last[line][i]) {
			const ui_bitmap_t glyph = portapack_font_glyph(&font_fixed_8x16, pad[i]);
			portapack_draw_bitmap(p, glyph, fg, color_background);
			netrf_ui_last[line][i] = pad[i];
		}
		p.x += 8;
	}
	last_fg[line] = fg;
}

/* Right-aligned unsigned number with an optional k / M suffix, into exactly `width` characters. */
static void netrf_ui_num(char* out, uint32_t v, const size_t width)
{
	char suffix = 0;
	if (v >= 10000000u) {
		v /= 1000000u;
		suffix = 'M';
	} else if (v >= 100000u) {
		v /= 1000u;
		suffix = 'k';
	}
	size_t pos = width;
	if (suffix) {
		out[--pos] = suffix;
	}
	do {
		out[--pos] = '0' + v % 10;
		v /= 10;
	} while (v && pos > 0);
	while (pos > 0) {
		out[--pos] = ' ';
	}
}

static void netrf_ui_draw_static(void)
{
	netrf_ui_on = true;
	for (int l = 0; l < NETRF_LINES; l++) {
		for (int i = 0; i < NETRF_COL_CHARS; i++) {
			netrf_ui_last[l][i] = 0; /* force a full first draw */
		}
	}
	const ui_point_t logo_at = {154, 40};
	portapack_draw_bitmap(logo_at, netrf_logo, netrf_bone, color_background);
	netrf_ui_text(174, 114, "NetRF", netrf_magenta);
	netrf_ui_next = 0;
	netrf_ui_tick();
}

void netrf_ui_tick(void)
{
	if (!netrf_ui_on) {
		return;
	}
	const uint64_t now = systick_counter;
	if (now < netrf_ui_next) {
		return;
	}
	netrf_ui_next = now + 50; /* twice a second */

	netrf_status_t st;
	netrf_status(&st);
	char buf[NETRF_COL_CHARS + 1];
	buf[NETRF_COL_CHARS] = 0;

	netrf_ui_line(0, netrf_personality_ncm ? "USB NET" : "HACKRF", netrf_personality_ncm ? netrf_magenta : netrf_cyan);

	switch (netrf_host_kind()) {
	case 3: netrf_ui_line(1, "IPHONE", netrf_magenta); break;
	case 2: netrf_ui_line(1, "MAC/PC", netrf_cyan); break;
	case 1: netrf_ui_line(1, "HOST...", netrf_amber); break;
	default: netrf_ui_line(1, "NO HOST", netrf_gray); break;
	}

	if (!netrf_personality_ncm) {
		netrf_ui_line(2, "", netrf_gray);
	} else if (st.link_up && st.leased) {
		netrf_ui_line(2, "LINK UP", netrf_green);
	} else if (st.link_up) {
		netrf_ui_line(2, "LINK...", netrf_amber);
	} else {
		netrf_ui_line(2, "NO LINK", netrf_gray);
	}

	const transceiver_mode_t mode = transceiver_request.mode;
	if (st.net_rx) {
		netrf_ui_line(3, "NET I/Q", netrf_magenta);
	} else if (mode == TRANSCEIVER_MODE_RX) {
		netrf_ui_line(3, "USB I/Q", netrf_cyan);
	} else if (mode == TRANSCEIVER_MODE_TX) {
		netrf_ui_line(3, "USB TX", netrf_amber);
	} else if (mode == TRANSCEIVER_MODE_OFF) {
		netrf_ui_line(3, "READY", netrf_bone);
	} else {
		netrf_ui_line(3, "USB", netrf_cyan);
	}

	/* Network stream rate in MB/s with one decimal, measured over the time since the last update. */
	const uint64_t dt = now - netrf_ui_last_tick;
	const uint32_t dpk = st.packets - netrf_ui_last_pk;
	const uint32_t m4 = m0_state.m4_count;
	const uint32_t dm4 = m4 - netrf_ui_last_m4;
	netrf_ui_last_tick = now;
	netrf_ui_last_pk = st.packets;
	netrf_ui_last_m4 = m4;
	/* Bytes this interval: network packets, or the sample bytes the USB side moved (stock streaming). */
	const uint64_t bytes = st.net_rx ? (uint64_t) dpk * st.payload : (mode == TRANSCEIVER_MODE_RX ? dm4 : 0);
	if (bytes && dt > 0) {
		const uint32_t tenths = (uint32_t) ((bytes * 10u * 100u) / (dt * 1000000u));
		buf[0] = tenths >= 1000 ? '0' + (tenths / 1000) % 10 : ' ';
		buf[1] = tenths >= 100 ? '0' + (tenths / 100) % 10 : ' ';
		buf[2] = '0' + (tenths / 10) % 10;
		buf[3] = '.';
		buf[4] = '0' + tenths % 10;
		buf[5] = 'M';
		buf[6] = 'B';
		netrf_ui_line(4, buf, netrf_bone);
	} else {
		netrf_ui_line(4, "", netrf_bone);
	}

	buf[0] = 'P';
	buf[1] = 'K';
	netrf_ui_num(buf + 2, st.packets, NETRF_COL_CHARS - 2);
	netrf_ui_line(5, buf, netrf_gray);

	buf[0] = 'D';
	buf[1] = 'R';
	netrf_ui_num(buf + 2, st.drops, NETRF_COL_CHARS - 2);
	netrf_ui_line(6, buf, st.drops ? netrf_amber : netrf_gray);

#ifdef NETRF_PROBE
	buf[0] = 'S';
	buf[1] = 'U';
	netrf_ui_num(buf + 2, netrf_probe_count(), NETRF_COL_CHARS - 2);
	netrf_ui_line(7, buf, netrf_cyan);
#else
	netrf_ui_line(7, st.leased ? "IP .0.2" : "", netrf_gray);
#endif
}
