/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From apps/cell_scan: cc -std=c11 -Imain -I../../components/common/esp_sdr/include tests/sib1_test.c main/sib1.c -o sib1_test && ./sib1_test */
#include <assert.h>
#include <stdio.h>
#include "scan.h"

int main(void)
{
	/* Synthetic SIB1 prefix through freqBandIndicator. PLMNs 001-01 and 001-099,
	 * with the second MCC inherited from the first. */
	uint8_t msg[] = {0x40, 0xc0, 0x04, 0x03, 0x42, 0x66, 0x24, 0x68, 0x24, 0x68, 0xac, 0xf0, 0x80, 0xc0};
	struct sib1_info si;
	assert(sib1_cell(msg, sizeof(msg), &si) == 0);
	assert(si.nplmn == 2);
	assert(si.plmn[0].mcc == 1 && si.plmn[0].mnc == 1 && si.plmn[0].mnc_digits == 2);
	assert(si.plmn[1].mcc == 1 && si.plmn[1].mnc == 99 && si.plmn[1].mnc_digits == 3);
	assert(si.tac == 0x1234 && si.cell_id == 0x1234567 && si.band == 7);
	for (int n = 0; n < (int)sizeof(msg); n++) assert(sib1_cell(msg, n, &si) == -1);

	/* Same fields, but the first PLMN has no MCC to inherit. */
	const uint8_t missing[] = {0x40, 0x80, 0x34, 0x26, 0x62, 0x46, 0x82, 0x46, 0x8a, 0xcf, 0x08, 0x0c};
	assert(sib1_cell(missing, sizeof(missing), &si) == -1);

	msg[2] = 0x28; /* MCC 00A */
	assert(sib1_cell(msg, sizeof(msg), &si) == -1);
	msg[2] = 0x04;
	msg[3] = 0x1f; /* MNC 0F */
	assert(sib1_cell(msg, sizeof(msg), &si) == -1);
	puts("SIB1 PLMN decoding passed");
}
