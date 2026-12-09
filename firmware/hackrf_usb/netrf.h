/*
 * NetRF: HackRF as a USB Ethernet (CDC-NCM) device, so hosts with no third-party USB driver support
 * (iPhone) can reach the radio through their built-in NCM driver and plain UDP sockets.
 *
 * This file is part of a HackRF firmware fork and is licensed under the GNU General Public License,
 * version 2 or later, like the rest of the HackRF firmware.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <usb_type.h>
#include <usb_request.h>

/* ---- USB side (netrf_usb.c) ---- */

void netrf_usb_init(void);
void netrf_usb_configuration_changed(usb_device_t* const device);
usb_request_status_t netrf_standard_request(usb_endpoint_t* const endpoint, const usb_transfer_stage_t stage);
usb_request_status_t netrf_class_request(usb_endpoint_t* const endpoint, const usb_transfer_stage_t stage);

/* Main-loop pump: parses received NTBs, runs the network stack, ships finished NTBs. */
void netrf_poll(void);

/* True once the host selected the data interface's active setting. */
bool netrf_link_up(void);

/* Reserve room for one Ethernet frame of up to max_len bytes in the NTB being built. NULL when both IN
 * buffers are in flight. Call netrf_tx_commit with the real length (<= max_len) before the next alloc. */
uint8_t* netrf_tx_alloc(size_t max_len);
void netrf_tx_commit(size_t len);
/* Ship the NTB being built now (used after control replies so they don't wait for a full block). */
void netrf_tx_flush(void);
/* Free space for frames in the NTB being built (0 when none can be allocated). */
size_t netrf_tx_room(void);

typedef struct {
	uint32_t ntb_out;       // NTBs received from the host
	uint32_t ntb_out_bad;   // malformed NTBs dropped
	uint32_t frames_in;     // Ethernet frames delivered to the stack
	uint32_t ntb_in;        // NTBs sent to the host
	uint32_t frames_out;    // Ethernet frames sent
	uint32_t tx_full;       // allocations refused (both IN buffers busy)
	uint32_t alt_sets;      // SET_INTERFACE calls on the data interface
	uint32_t ntb_in_size;   // NTB size the host asked for
} netrf_stats_t;

extern netrf_stats_t netrf_stats;

/* ---- Network side (netrf_net.c) ---- */

void netrf_net_rx(const uint8_t* frame, size_t len);
void netrf_net_poll(void);
void netrf_net_link_changed(bool up);

/* Real IQ streaming, driven from rx_mode (usb_api_transceiver.c). */
void netrf_rx_begin(void);
void netrf_rx_end(void);
/* Payload bytes per packet, or 0 when no stream target (don't consume samples then). */
uint32_t netrf_rx_payload(void);
/* One packet from up to two segments (ring wrap). False when no NTB space: retry later. */
bool netrf_rx_emit(const uint8_t* a, uint32_t alen, const uint8_t* b, uint32_t blen);

/* ---- Radio control (netrf_radio.c), main-loop context. Return radio_error_t (1 = OK). ---- */
int netrf_radio_set_freq(uint64_t hz);
int netrf_radio_set_rate(uint32_t freq_hz, uint32_t divider);
int netrf_radio_set_filter(uint32_t bandwidth_hz);
int netrf_radio_set_gain(char which, uint8_t value); // 'L' LNA dB, 'V' VGA dB, 'A' amp, 'B' bias tee
void netrf_radio_mode(uint8_t mode);                 // 0 off, 1 rx

/* Boot breadcrumbs, readable after a reset (e.g. with Mayhem's read_memory). */
#define NETRF_CRUMB_BASE ((volatile uint32_t*) 0x1000FF00)
#define NETRF_CRUMB(n) do { NETRF_CRUMB_BASE[0] = 0x3146524Eu; NETRF_CRUMB_BASE[1] = (n); NETRF_CRUMB_BASE[2] |= (1u << (n)); } while (0)

/* Endpoints of the NCM function (interface 0 keeps the stock 0x81 / 0x02). */
#define NETRF_NCM_INT_EP 0x83
#define NETRF_NCM_IN_EP  0x84
#define NETRF_NCM_OUT_EP 0x04

/* RX ownership: true once (then cleared) when NetRF's 'M 1' started the current RX. */
bool netrf_take_rx_owner(void);
bool netrf_rx_is_active(void);

typedef struct {
	bool link_up;    // host selected the NCM data interface
	bool leased;     // host took 10.77.0.2 by DHCP
	bool net_rx;     // IQ streaming over the network
	uint32_t packets; // IQ packets sent this stream
	uint32_t drops;   // samples lost (M0 shortfalls + ring laps)
	uint32_t payload; // IQ bytes per packet
} netrf_status_t;
void netrf_status(netrf_status_t* st);

/* PortaPack screen panel (common/netrf_ui.inc), refreshed from netrf_poll. */
void netrf_ui_tick(void);
extern bool netrf_personality_ncm;
uint8_t netrf_host_kind(void);
void netrf_probe_clear(void);
uint32_t netrf_probe_count(void);
void netrf_probe_boot(void);
void netrf_probe_note(uint32_t tag, uint32_t value);
usb_request_status_t netrf_vendor_request(usb_endpoint_t* const endpoint, const usb_transfer_stage_t stage);
usb_request_status_t usb_vendor_request(usb_endpoint_t* const endpoint, const usb_transfer_stage_t stage);

void netrf_watchdog_start(void);
void netrf_watchdog_feed(void);
void netrf_reboot_now(void);
void netrf_rx_note_skip(uint32_t bytes);
