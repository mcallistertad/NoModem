/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From components/usim: cc -std=c11 -Iinclude tests/sec1210_test.c sec1210.c usim.c -o sec1210_test && ./sec1210_test */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "sec1210.h"

/* Synthetic slot 0. Check each outgoing UART frame before queuing the reply. */
struct step {
	uint8_t type, arg, len, data[12], size, reply[13];
};
#define AID 0xa0, 0, 0, 0, 0x87, 0x10, 2
static const struct step script[] = {
	{0x62, 3, 0, {0}, 2, {0x3b, 0}}, /* 1.8 V */
	{0x6c, 0, 0, {0}, 5, {0x11, 0, 0, 10, 0}}, /* T=0 */
	{0x6f, 0, 7, {0, 0xa4, 0, 0x0c, 2, 0x3f, 0}, 2, {0x90, 0}},
	{0x6f, 0, 7, {0, 0xa4, 0, 0x0c, 2, 0x2f, 0}, 2, {0x90, 0}},
	{0x6f, 0, 5, {0, 0xb2, 1, 4, 0}, 13, {0x61, 9, 0x4f, 7, AID, 0x90, 0}},
	{0x6f, 0, 12, {0, 0xa4, 4, 0x0c, 7, AID}, 2, {0x90, 0}},
	{0x6f, 0, 7, {0, 0xa4, 0, 0x0c, 2, 0x6f, 7}, 2, {0x90, 0}},
	{0x6f, 0, 5, {0, 0xb0, 0, 0, 9}, 11, {8, 9, 0x10, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0x90, 0}},
};
enum { steps = sizeof(script) / sizeof(script[0]) };
enum fault { none, timeout, bad_atr, t1, removed, wrong_seq, wrong_slot, failed, oversized, bad_lrc, off_timeout };
struct port {
	enum fault fault;
	int next, off;
	uint8_t rx[40];
	size_t pos, size;
};

static uint8_t lrc(const uint8_t *p, size_t n)
{
	uint8_t v = 0;
	while (n--) v ^= *p++;
	return v;
}

static int send_frame(void *ctx, const uint8_t *p, size_t n)
{
	struct port *port = ctx;
	assert(!port->off && n >= 13 && !lrc(p, n));
	assert(p[0] == 3 && p[1] == 6 && p[7] == 0 && p[8] == port->next + 1);
	port->off = p[2] == 0x63;
	assert(port->off || port->next < steps);
	struct step s = port->off ? (struct step){.type = 0x63} : script[port->next++];
	assert(p[2] == s.type && n == 13u + s.len && p[3] == s.len && !p[4] && !p[5] && !p[6]);
	assert(p[9] == s.arg && !p[10] && !p[11] && !memcmp(p + 12, s.data, s.len));

	port->pos = port->size = 0;
	if (port->fault == timeout && s.type == 0x62) return 0;
	if (port->fault == off_timeout && port->off) return 0;
	if (port->fault == bad_atr && s.type == 0x62) s.reply[0] = 0;
	uint8_t *r = port->rx;
	const int last = !port->off && port->next == steps;
	if (port->fault == none && s.type == 0x62) {
		*r++ = 0x50;
		*r++ = 3; /* Card insertion at startup. */
	}
	if (last && port->fault == none) {
		/* CCID time extension for sequence 8. Wait without re-sending READ BINARY. */
		const uint8_t wait[] = {3, 6, 0x80, 0, 0, 0, 0, 0, 8, 0x80, 1, 0, 0x0c};
		memcpy(r, wait, sizeof(wait));
		r += sizeof(wait);
	}
	if (last && port->fault == removed) {
		*r++ = 0x50;
		*r++ = 2; /* Removal just before an otherwise valid identity response. */
	}
	memset(r, 0, 12);
	r[0] = 3;
	r[1] = 6;
	r[2] = port->off ? 0x81 : s.type == 0x6c ? 0x82 : 0x80;
	r[8] = p[8];
	r[9] = port->off; /* ICC present but inactive after power-off. */
	if (port->fault == t1 && s.type == 0x6c) {
		r[11] = 1;
		s.size = 7;
		memcpy(s.reply, (uint8_t[]){0x11, 0x10, 0, 0x4d, 0, 32, 0}, 7);
	}
	r[3] = s.size;
	memcpy(r + 12, s.reply, s.size);
	if (last) {
		if (port->fault == wrong_seq) r[8]--;
		if (port->fault == wrong_slot) r[7] = 1;
		if (port->fault == failed) r[9] = 0x40;
		if (port->fault == oversized) r[6] = 1;
	}
	r[12 + s.size] = lrc(r, 12 + s.size);
	if (last && port->fault == bad_lrc) r[12 + s.size] ^= 1;
	port->size = (size_t)(r - port->rx) + 13 + s.size;
	return 0;
}

static int recv_bytes(void *ctx, uint8_t *p, size_t n)
{
	struct port *port = ctx;
	if (n > port->size - port->pos) return -ETIMEDOUT;
	memcpy(p, port->rx + port->pos, n);
	port->pos += n;
	return 0;
}

int main(void)
{
	for (int fault = none; fault <= off_timeout; fault++) {
		struct port port = {.fault = fault};
		const struct sec1210_io io = {.ctx = &port, .write = send_frame, .read = recv_bytes};
		char imsi[16];
		memset(imsi, 'X', sizeof(imsi));
		int rc = sec1210_read_imsi(&io, imsi);
		int expected = fault == timeout || fault == bad_atr ? 1 : fault == t1 ? 2 : steps;
		assert(port.off && port.next == expected);
		if (fault == none) assert(!rc && !memcmp(imsi, "001010123456789", sizeof(imsi)));
		else assert(rc < 0 && !memcmp(imsi, (char[16]){0}, sizeof(imsi)));
	}
	puts("SEC1210 transport passed");
}
