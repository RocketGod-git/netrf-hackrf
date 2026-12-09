/*
 * NetRF network side: the smallest IPv4 stack that lets a phone talk to the radio over USB NCM.
 * ARP, ICMP echo, a one-lease DHCP server, and UDP control + data on port 7700.
 * Licensed under the GNU GPL v2 or later.
 *
 * Addressing: the HackRF is 10.77.0.1, the host gets 10.77.0.2 by DHCP (no router option, so the
 * phone keeps its normal internet path). Hosts that skip DHCP still reach us by ARP on any address
 * we're asked for in 10.77.0.0/24 or 169.254.0.0/16 via the subnet broadcast.
 *
 * Control protocol (UDP 7700, all integers big-endian). Every request starts "NR", a version byte (1)
 * and a command byte; replies echo the command with the 0x80 bit set.
 *   'H' hello           -> "NR" 1 'H'|0x80, then a text banner
 *   'S' stream start    u16 dst_port, u16 payload_bytes (64..1400), u32 packets (0 = until stopped)
 *   'X' stream stop
 *   'E' echo            any payload, echoed back
 *   'T' stats           -> counters
 * Data packets (to the host's dst_port): "NRD0", u32 sequence, then payload bytes.
 * Stage 1 payload is a test pattern (byte i = (seq + i) & 0xff) so the host can check every byte.
 */

#include "netrf.h"

#include <string.h>

#define CTRL_PORT 7700u
#define DHCP_SERVER_PORT 67u
#define DHCP_CLIENT_PORT 68u

static const uint8_t dev_mac[6] = {0x02, 0x52, 0x47, 0x00, 0x00, 0x01};
static const uint8_t bcast_mac[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
#define DEV_IP   0x0A4D0001u // 10.77.0.1
#define HOST_IP  0x0A4D0002u // 10.77.0.2
#define NETMASK  0xFFFFFF00u

static uint16_t ip_id;
static bool link_up;
static bool leased;

/* Stream state. */
static bool streaming;
static uint8_t stream_mac[6];
static uint32_t stream_ip;
static uint16_t stream_port;
static uint16_t stream_payload = 1024;
static uint32_t stream_seq;
static uint32_t stream_limit;

/* Counters for 'T'. */
static uint32_t rx_arp, rx_icmp, rx_udp, rx_dhcp, rx_ctrl, rx_other;

static inline uint16_t be16(const uint8_t* p) { return (p[0] << 8) | p[1]; }
static inline uint32_t be32(const uint8_t* p) { return ((uint32_t) p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static inline void wbe16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static inline void wbe32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static uint16_t csum(const uint8_t* p, size_t n, uint32_t sum)
{
	while (n > 1) { sum += (p[0] << 8) | p[1]; p += 2; n -= 2; }
	if (n) sum += p[0] << 8;
	while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
	return (uint16_t) ~sum;
}

void netrf_net_link_changed(bool up)
{
	link_up = up;
	if (!up) leased = false;
	if (!up) streaming = false;
}

/* Builds Ethernet + IPv4 + UDP headers at f; returns pointer to the UDP payload. */
static uint8_t* udp_headers(uint8_t* f, const uint8_t* dmac, uint32_t dip, uint16_t sport, uint16_t dport, size_t plen)
{
	memcpy(f, dmac, 6);
	memcpy(f + 6, dev_mac, 6);
	wbe16(f + 12, 0x0800);
	uint8_t* ip = f + 14;
	ip[0] = 0x45; ip[1] = 0;
	wbe16(ip + 2, 20 + 8 + plen);
	wbe16(ip + 4, ip_id++);
	wbe16(ip + 6, 0x4000); // don't fragment
	ip[8] = 64; ip[9] = 17;
	wbe16(ip + 10, 0);
	wbe32(ip + 12, DEV_IP);
	wbe32(ip + 16, dip);
	wbe16(ip + 10, csum(ip, 20, 0));
	uint8_t* udp = ip + 20;
	wbe16(udp, sport); wbe16(udp + 2, dport);
	wbe16(udp + 4, 8 + plen);
	wbe16(udp + 6, 0); // UDP checksum optional on IPv4
	return udp + 8;
}

static void send_udp(const uint8_t* dmac, uint32_t dip, uint16_t sport, uint16_t dport, const uint8_t* data, size_t len)
{
	uint8_t* f = netrf_tx_alloc(42 + len);
	if (!f) return;
	memcpy(udp_headers(f, dmac, dip, sport, dport, len), data, len);
	netrf_tx_commit(42 + len);
	netrf_tx_flush();
}

/* ---- ARP ---- */
static void arp_rx(const uint8_t* f, size_t len)
{
	if (len < 42) return;
	const uint8_t* a = f + 14;
	if (be16(a) != 1 || be16(a + 2) != 0x0800 || be16(a + 6) != 1) return; // request only
	uint32_t tip = be32(a + 24);
	if (tip != DEV_IP) return;
	uint8_t* r = netrf_tx_alloc(60);
	if (!r) return;
	memcpy(r, a + 8, 6);
	memcpy(r + 6, dev_mac, 6);
	wbe16(r + 12, 0x0806);
	uint8_t* o = r + 14;
	wbe16(o, 1); wbe16(o + 2, 0x0800); o[4] = 6; o[5] = 4; wbe16(o + 6, 2);
	memcpy(o + 8, dev_mac, 6); wbe32(o + 14, DEV_IP);
	memcpy(o + 18, a + 8, 6); memcpy(o + 24, a + 14, 4);
	netrf_tx_commit(42);
	netrf_tx_flush();
}

/* ---- DHCP (one lease) ---- */
static void dhcp_rx(const uint8_t* f, const uint8_t* d, size_t len)
{
	if (len < 240 || d[0] != 1 || be32(d + 236) != 0x63825363) return;
	uint8_t type = 0;
	for (size_t i = 240; i + 1 < len && d[i] != 255;) {
		if (d[i] == 0) { i++; continue; }
		if (d[i] == 53 && d[i + 1] >= 1) type = d[i + 2];
		i += 2 + d[i + 1];
	}
	uint8_t reply;
	if (type == 1) reply = 2;      // DISCOVER -> OFFER
	else if (type == 3) { reply = 5; leased = true; } // REQUEST -> ACK
	else return;
	static uint8_t m[300];
	memset(m, 0, sizeof m);
	m[0] = 2; m[1] = 1; m[2] = 6;
	memcpy(m + 4, d + 4, 4);  // xid
	memcpy(m + 10, d + 10, 2); // flags
	wbe32(m + 16, HOST_IP);   // yiaddr
	wbe32(m + 20, DEV_IP);    // siaddr
	memcpy(m + 28, d + 28, 16); // chaddr
	wbe32(m + 236, 0x63825363);
	uint8_t* o = m + 240;
	*o++ = 53; *o++ = 1; *o++ = reply;
	*o++ = 54; *o++ = 4; wbe32(o, DEV_IP); o += 4;
	*o++ = 51; *o++ = 4; wbe32(o, 86400); o += 4;
	*o++ = 1;  *o++ = 4; wbe32(o, NETMASK); o += 4;
	*o++ = 255;
	size_t mlen = (size_t) (o - m);
	if (mlen < 300) mlen = 300;
	(void) f;
	send_udp(bcast_mac, 0xFFFFFFFFu, DHCP_SERVER_PORT, DHCP_CLIENT_PORT, m, mlen);
}

/* ---- Control ---- */
static void ctrl_rx(const uint8_t* f, uint32_t sip, uint16_t sport, const uint8_t* d, size_t len)
{
	if (len < 4 || d[0] != 'N' || d[1] != 'R' || d[2] != 1) return;
	static uint8_t r[1500];
	size_t n = 4;
	r[0] = 'N'; r[1] = 'R'; r[2] = 1; r[3] = d[3] | 0x80;
	switch (d[3]) {
	case 'H': {
		static const char banner[] = "NetRF stage1 HackRF Pro NCM";
		memcpy(r + 4, banner, sizeof banner - 1);
		n += sizeof banner - 1;
		break;
	}
	case 'S':
		if (len < 12) return;
		memcpy(stream_mac, f + 6, 6);
		stream_ip = sip;
		stream_port = be16(d + 4);
		stream_payload = be16(d + 6);
		if (stream_payload < 64) stream_payload = 64;
		if (stream_payload > 1400) stream_payload = 1400;
		stream_limit = be32(d + 8);
		stream_seq = 0;
		streaming = true;
		break;
	case 'X':
		streaming = false;
		wbe32(r + 4, stream_seq);
		n += 4;
		break;
	case 'E':
		if (len > sizeof r) len = sizeof r;
		memcpy(r + 4, d + 4, len - 4);
		n = len;
		break;
	/* ---- Radio (stage 2). Each reply carries a status byte: 1 = RADIO_OK, else the radio_error_t. ---- */
	case 'F': // u64 frequency Hz
		if (len < 12) return;
		r[n++] = (uint8_t) netrf_radio_set_freq(((uint64_t) be32(d + 4) << 32) | be32(d + 8));
		break;
	case 'R': // u32 freq_hz, u32 divider (libhackrf's fractional sample-rate pair; rate = freq_hz / divider)
		if (len < 12) return;
		r[n++] = (uint8_t) netrf_radio_set_rate(be32(d + 4), be32(d + 8));
		break;
	case 'W': // u32 baseband filter bandwidth Hz
		if (len < 8) return;
		r[n++] = (uint8_t) netrf_radio_set_filter(be32(d + 4));
		break;
	case 'L': case 'V': case 'A': case 'B': // u8 value: LNA dB, VGA dB, RF amp 0/1, bias tee 0/1
		if (len < 5) return;
		r[n++] = (uint8_t) netrf_radio_set_gain(d[3], d[4]);
		break;
	case 'M': // u8 mode (0 off, 1 rx), u16 dst_port, u16 payload
		if (len < 9) return;
		memcpy(stream_mac, f + 6, 6);
		stream_ip = sip;
		stream_port = be16(d + 5);
		stream_payload = be16(d + 7) & ~1u;
		if (stream_payload < 64) stream_payload = 64;
		if (stream_payload > 1400) stream_payload = 1400;
		streaming = false;
		netrf_radio_mode(d[4]);
		r[n++] = d[4];
		break;
	case 'Z': // reboot (back to Mayhem when launched from its HackRF mode)
		send_udp(f + 6, sip, CTRL_PORT, sport, r, n);
		netrf_reboot_now();
		return;
	case 'T': {
		const uint32_t v[] = {
			netrf_stats.ntb_out, netrf_stats.ntb_out_bad, netrf_stats.frames_in, netrf_stats.ntb_in,
			netrf_stats.frames_out, netrf_stats.tx_full, netrf_stats.alt_sets, netrf_stats.ntb_in_size,
			rx_arp, rx_icmp, rx_udp, rx_dhcp, rx_ctrl, rx_other, stream_seq, streaming,
		};
		for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) { wbe32(r + n, v[i]); n += 4; }
		break;
	}
	default:
		return;
	}
	send_udp(f + 6, sip, CTRL_PORT, sport, r, n);
}

/* ---- IPv4 ---- */
static void ipv4_rx(const uint8_t* f, size_t len)
{
	if (len < 34) return;
	const uint8_t* ip = f + 14;
	if ((ip[0] >> 4) != 4) return;
	size_t ihl = (ip[0] & 0x0f) * 4u;
	size_t tot = be16(ip + 2);
	if (ihl < 20 || tot < ihl || 14 + tot > len) return;
	uint32_t sip = be32(ip + 12), dip = be32(ip + 16);
	bool for_us = dip == DEV_IP || dip == 0xFFFFFFFFu || dip == (DEV_IP | ~NETMASK) ||
		(dip & 0xFFFF0000u) == 0xA9FE0000u; // 169.254/16 (incl. its broadcast)
	if (!for_us) return;
	const uint8_t* p = ip + ihl;
	size_t plen = tot - ihl;

	if (ip[9] == 1 && plen >= 8 && p[0] == 8 && dip == DEV_IP) { // ICMP echo request
		rx_icmp++;
		uint8_t* r = netrf_tx_alloc(14 + tot);
		if (!r) return;
		memcpy(r, f + 6, 6); memcpy(r + 6, dev_mac, 6); wbe16(r + 12, 0x0800);
		memcpy(r + 14, ip, tot);
		uint8_t* rip = r + 14;
		wbe32(rip + 12, DEV_IP); wbe32(rip + 16, sip);
		rip[8] = 64; wbe16(rip + 10, 0); wbe16(rip + 10, csum(rip, ihl, 0));
		uint8_t* ic = rip + ihl;
		ic[0] = 0; wbe16(ic + 2, 0); wbe16(ic + 2, csum(ic, plen, 0));
		netrf_tx_commit(14 + tot);
		netrf_tx_flush();
		return;
	}
	if (ip[9] == 17 && plen >= 8) {
		rx_udp++;
		uint16_t sport = be16(p), dport = be16(p + 2), ulen = be16(p + 4);
		if (ulen < 8 || ulen > plen) return;
		const uint8_t* d = p + 8;
		size_t dlen = ulen - 8;
		if (dport == DHCP_SERVER_PORT) { rx_dhcp++; dhcp_rx(f, d, dlen); }
		else if (dport == CTRL_PORT) { rx_ctrl++; ctrl_rx(f, sip, sport, d, dlen); }
		return;
	}
	rx_other++;
}

void netrf_net_rx(const uint8_t* frame, size_t len)
{
	if (len < 14) return;
	switch (be16(frame + 12)) {
	case 0x0806: rx_arp++; arp_rx(frame, len); break;
	case 0x0800: ipv4_rx(frame, len); break;
	default: rx_other++; break;
	}
}

/* ---- Real IQ (stage 2). The transceiver's RX loop hands us samples from its bulk ring (possibly split at the
 * ring wrap); we wrap them in one UDP packet: "NRD1", u32 sequence, u32 M0 shortfall count, raw 8-bit signed IQ. ---- */
#include <m0_state.h>

static uint32_t rx_seq;
static uint32_t rx_skipped; /* bytes dropped because the DMA lapped us */
static bool rx_active;

void netrf_rx_begin(void) { rx_seq = 0; rx_skipped = 0; rx_active = true; }
void netrf_rx_note_skip(uint32_t bytes) { rx_skipped += bytes; }
void netrf_rx_end(void) { rx_active = false; }
bool netrf_rx_is_active(void) { return rx_active; }

void netrf_status(netrf_status_t* st)
{
	st->link_up = link_up;
	st->leased = link_up && leased;
	st->net_rx = rx_active && link_up && stream_port != 0;
	st->packets = rx_seq;
	st->drops = m0_state.num_shortfalls + rx_skipped;
	st->payload = stream_payload;
}

uint32_t netrf_rx_payload(void)
{
	return (rx_active && link_up && stream_port != 0) ? stream_payload : 0;
}

bool netrf_rx_emit(const uint8_t* a, uint32_t alen, const uint8_t* b, uint32_t blen)
{
	const uint32_t P = alen + blen;
	const size_t flen = 42 + 12 + P;
	uint8_t* fr = netrf_tx_alloc(flen);
	if (!fr) return false;
	uint8_t* d = udp_headers(fr, stream_mac, stream_ip, CTRL_PORT, stream_port, 12 + P);
	d[0] = 'N'; d[1] = 'R'; d[2] = 'D'; d[3] = '1';
	wbe32(d + 4, rx_seq++);
	wbe32(d + 8, m0_state.num_shortfalls + rx_skipped);
	memcpy(d + 12, a, alen);
	if (blen) memcpy(d + 12 + alen, b, blen);
	netrf_tx_commit(flen);
	return true;
}

/* Fills every free NTB slot with stream packets. */
void netrf_net_poll(void)
{
	if (!streaming || !link_up) return;
	const size_t flen = 42 + 8 + stream_payload;
	uint32_t guard = 64;
	while (guard-- && streaming) {
		uint8_t* fr = netrf_tx_alloc(flen);
		if (!fr) break;
		uint8_t* d = udp_headers(fr, stream_mac, stream_ip, CTRL_PORT, stream_port, 8 + stream_payload);
		d[0] = 'N'; d[1] = 'R'; d[2] = 'D'; d[3] = '0';
		wbe32(d + 4, stream_seq);
		uint8_t* q = d + 8;
		uint8_t v = (uint8_t) stream_seq;
		for (uint16_t i = 0; i < stream_payload; i++) q[i] = v++;
		netrf_tx_commit(flen);
		stream_seq++;
		if (stream_limit && stream_seq >= stream_limit) { streaming = false; netrf_tx_flush(); }
	}
}
