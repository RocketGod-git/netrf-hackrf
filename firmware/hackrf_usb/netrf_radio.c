/*
 * NetRF radio control for HackRF firmware with the register-based radio API (upstream 2026-11+). Each call
 * writes the same radio registers the stock USB vendor request does, into the REQUESTED bank; radio_update()
 * in the transceiver loops applies them. GPL v2 or later.
 */

#include "netrf.h"

#include <fixed_point.h>
#include <radio.h>

#include "usb_api_transceiver.h"

/* Fractional sample rate to units of 1/(2**36) Hz (same rounding as usb_api_transceiver.c). */
static fp_28_36_t netrf_round_sample_rate(uint64_t num, uint32_t denom)
{
	uint64_t q1, r1, q2, r2, q3;
	if (denom == 0) denom = 1;
	q1 = num / denom;
	r1 = num % denom;
	q2 = (r1 << 32) / denom;
	r2 = (r1 << 32) % denom;
	q3 = ((r2 << 4) + (denom >> 1)) / denom;
	return (q1 << 36) + (q2 << 4) + q3;
}

static int wr(radio_register_t reg, uint64_t value)
{
	return radio_reg_write(&radio, RADIO_BANK_REQUESTED, reg, value);
}

int netrf_radio_set_freq(uint64_t hz)
{
	int r = wr(RADIO_FREQUENCY_RF, hz * FP_ONE_HZ);
	wr(RADIO_FREQUENCY_IF, RADIO_UNSET);
	wr(RADIO_FREQUENCY_LO, RADIO_UNSET);
	wr(RADIO_IMAGE_REJECT, RADIO_UNSET);
	return r;
}

int netrf_radio_set_rate(uint32_t freq_hz, uint32_t divider)
{
	return wr(RADIO_SAMPLE_RATE, netrf_round_sample_rate(freq_hz, divider));
}

int netrf_radio_set_filter(uint32_t bandwidth_hz)
{
	wr(RADIO_BB_BANDWIDTH_TX, bandwidth_hz);
	return wr(RADIO_BB_BANDWIDTH_RX, bandwidth_hz);
}

int netrf_radio_set_gain(char which, uint8_t value)
{
	switch (which) {
	case 'L': return wr(RADIO_GAIN_RX_IF, value); // LNA, like usb_vendor_request_set_lna_gain
	case 'V': return wr(RADIO_GAIN_RX_BB, value); // VGA
	case 'A':
		wr(RADIO_GAIN_TX_RF, value ? 1 : 0);
		return wr(RADIO_GAIN_RX_RF, value ? 1 : 0);
	case 'B': return wr(RADIO_BIAS_TEE, value ? 1 : 0);
	default: return RADIO_ERR_INVALID_PARAM;
	}
}

static volatile bool rx_owner;

bool netrf_take_rx_owner(void)
{
	const bool o = rx_owner;
	rx_owner = false;
	return o;
}

void netrf_radio_mode(uint8_t mode)
{
	if (mode == 1) {
		rx_owner = true;
		request_transceiver_mode(TRANSCEIVER_MODE_RX);
	} else if (netrf_rx_is_active()) {
		/* Never stop a stream a USB host (libhackrf) started. */
		request_transceiver_mode(TRANSCEIVER_MODE_OFF);
	}
}
