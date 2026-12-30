/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Pure host test of the Release 8 capability encoding. No radio or SIM. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "s3_lte_dl.h"

static void check_band(unsigned band, uint8_t band_hi, uint8_t band_lo)
{
	/* TS 36.331, UE-EUTRA-Capability. In this one-band layout the 6-bit
	 * band offset spans bits 28..33, followed by halfDuplex at bit 34. */
	const uint8_t expected[11] = {0x80, 0, 0, band_hi, band_lo | 0x20, 0, 0x80};
	uint8_t raw[11], message[15];
	assert(s3_lte_ue_eutra_capability(band, raw, sizeof(raw)) == 11);
	assert(!memcmp(raw, expected, sizeof(raw)));
	assert(s3_lte_ue_eutra_capability(band, raw, sizeof(raw) - 1) == -ENOSPC);

	/* UECapabilityInformation-r8 wraps the same octets starting at bit 28. */
	for (unsigned tx = 0; tx < 4; tx++) {
		assert(s3_lte_rrc_ue_capability_information(tx, band, true, message, sizeof(message)) == 15);
		assert(message[0] == (0x38 | (tx << 1)) && message[1] == 1);
		assert(message[2] == 0 && (message[3] >> 4) == 11);
		for (size_t i = 0; i < sizeof(raw); i++) {
			uint8_t octet = (uint8_t)((message[3 + i] << 4) | (message[4 + i] >> 4));
			assert(octet == expected[i]);
		}
		assert(!(message[14] & 15));
	}
	assert(s3_lte_rrc_ue_capability_information(0, band, true, message, sizeof(message) - 1) == -ENOSPC);
	assert(s3_lte_rrc_ue_capability_information(0, band, false, message, 2) == 2);
	assert(message[0] == 0x38 && message[1] == 0);
}

int main(void)
{
	check_band(1, 0, 0);
	check_band(7, 1, 0x80);
	puts("B1 and B7 half-duplex capability encoding passed");
}
