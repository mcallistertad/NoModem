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
enum fault {
	normal, no_answer, bad_ts, one_byte_atr, short_atr, missing_td, bad_tck, multi_atr, t1, short_params,
	write_error, removed, replaced, hw_error, bad_sync, nak, wrong_type, wrong_seq, wrong_slot,
	failed, no_card, oversized, high_length, too_long, bad_lrc, chained, wait_removed, wait_data, wait_limit, wait_ok,
	off_timeout, off_active, off_data, truncated
};
struct port {
	enum fault fault;
	int next, off;
	/* Writes append. A failed operation may leave unread bytes before power-off. */
	uint8_t rx[256];
	size_t pos, size, cut;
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
	const enum fault fault = port->fault;
	assert(!port->off && n >= 13 && !lrc(p, n));
	assert(p[0] == 3 && p[1] == 6 && p[7] == 0 && p[8] == port->next + 1);
	port->off = p[2] == 0x63;
	assert(port->off || port->next < steps);
	struct step s = port->off ? (struct step){.type = 0x63} : script[port->next++];
	assert(p[2] == s.type && n == 13u + s.len && p[3] == s.len && !p[4] && !p[5] && !p[6]);
	assert(p[9] == s.arg && !p[10] && !p[11] && !memcmp(p + 12, s.data, s.len));

	assert(port->size + 16 + 13 + sizeof(s.reply) <= sizeof(port->rx));
	uint8_t *r = port->rx + port->size;
	const int last = !port->off && port->next == steps;
	if (s.type == 0x62) {
		switch (fault) {
		case no_answer: return 0;
		case normal: *r++ = 0x50; *r++ = 3; break; /* Initial insertion */
		case bad_ts: s.reply[0] = 0; break;
		case one_byte_atr: s.size = 1; break;
		case short_atr: s.reply[1] = 5; break; /* Missing historical bytes */
		case missing_td: s.reply[1] = 0x80; break;
		case multi_atr:
		case bad_tck:
			/* Inverse convention, T=0 then T=1, one historical byte and a checksum. */
			s.size = 7;
			memcpy(s.reply, (uint8_t[]){0x3f, 0x91, 0x11, 0x80, 1, 0x42, 0x43}, s.size);
			if (fault == bad_tck) s.reply[6] ^= 1;
			break;
		default: break;
		}
	}
	if (s.type == 0x6c && fault == short_params) s.size--;
	if (port->off && fault == off_timeout) return 0;
	if (port->off && fault == off_data) s.size = 1;
	if (last) {
		switch (fault) {
		case write_error: return -EIO;
		case hw_error: *r++ = 0x51; break;
		case removed:
		case replaced: *r++ = 0x50; *r++ = fault == removed ? 2 : 3; break;
		case wait_ok:
		case wait_limit: {
			size_t count = fault == wait_ok ? 15 : 16;
			memset(r, 0x80, count); /* T=0 wait requests */
			r += count;
			break;
		}
		case normal:
		case wait_removed: {
			/* A CCID extension must not hide a card removal before the next reply. */
			uint8_t wait[] = {3, 6, 0x80, 0, 0, 0, 0, 0, 8, 0x80, 1, 0, 0x0c};
			if (fault == wait_removed) { wait[9] |= 2; wait[12] ^= 2; }
			memcpy(r, wait, sizeof(wait));
			r += sizeof(wait);
			break;
		}
		default: break;
		}
	}
	memset(r, 0, 12);
	r[0] = 3;
	r[1] = 6;
	r[2] = port->off ? 0x81 : s.type == 0x6c ? 0x82 : 0x80;
	r[8] = p[8];
	r[9] = port->off && fault != off_active;
	if (fault == t1 && s.type == 0x6c) {
		r[11] = 1;
		s.size = 7;
		memcpy(s.reply, (uint8_t[]){0x11, 0x10, 0, 0x4d, 0, 32, 0}, 7);
	}
	r[3] = s.size;
	memcpy(r + 12, s.reply, s.size);
	if (last) {
		switch (fault) {
		case bad_sync: r[0] = 0; break;
		case nak: r[1] = 0x15; break;
		case wrong_type: r[2] = 0x81; break;
		case wrong_seq: r[8]--; break;
		case wrong_slot: r[7] = 1; break;
		case failed: r[9] = 0x40; break;
		case no_card: r[9] = 0x42; break;
		case wait_data: r[9] = 0x80; break;
		case oversized: r[6] = 1; break;
		case high_length: r[5] = 1; break;
		case too_long: r[4] = 1; break;
		case chained: r[11] = 1; break;
		default: break;
		}
	}
	r[12 + s.size] = lrc(r, 12 + s.size);
	if (last && fault == bad_lrc) r[12 + s.size] ^= 1;
	port->size = (size_t)(r - port->rx) + (last && fault == truncated ? port->cut : 13u + s.size);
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

static void check(enum fault fault, int expected, int commands, size_t cut)
{
	struct port port = {.fault = fault, .cut = cut};
	const struct sec1210_io io = {.ctx = &port, .write = send_frame, .read = recv_bytes};
	char imsi[16];
	memset(imsi, 'X', sizeof(imsi));
	int rc = sec1210_read_imsi(&io, imsi);
	if (rc != expected) fprintf(stderr, "UART case %d, cut %zu, expected %d, got %d\n", fault, cut, expected, rc);
	assert(rc == expected && port.off && port.next == commands);
	if (!rc) assert(!memcmp(imsi, "001010123456789", sizeof(imsi)) && port.pos == port.size);
	else assert(!memcmp(imsi, (char[16]){0}, sizeof(imsi)));
}

int main(void)
{
	char out[16] = "stale";
	assert(sec1210_read_imsi(NULL, NULL) == -EINVAL);
	assert(sec1210_read_imsi(NULL, out) == -EINVAL && !out[0]);
	assert(sec1210_read_imsi(&(struct sec1210_io){0}, out) == -EINVAL);
	assert(sec1210_read_imsi(&(struct sec1210_io){.read = recv_bytes}, out) == -EINVAL);

	const struct { enum fault fault; int rc, commands; } cases[] = {
		{normal, 0, steps}, {wait_removed, -ENODEV, steps},
		{no_answer, -ETIMEDOUT, 1}, {bad_ts, -EBADMSG, 1}, {short_atr, -EBADMSG, 1},
		{one_byte_atr, -EBADMSG, 1}, {high_length, -EBADMSG, steps}, {wait_data, -EIO, steps},
		{missing_td, -EBADMSG, 1}, {bad_tck, -EBADMSG, 1}, {multi_atr, 0, steps},
		{t1, -ENOTSUP, 2}, {short_params, -EBADMSG, 2}, {write_error, -EIO, steps},
		{removed, -ENODEV, steps}, {replaced, -ENODEV, steps}, {hw_error, -EIO, steps},
		{bad_sync, -EBADMSG, steps}, {nak, -EIO, steps}, {wrong_type, -EBADMSG, steps},
		{wrong_seq, -EBADMSG, steps}, {wrong_slot, -EBADMSG, steps}, {failed, -EIO, steps},
		{no_card, -ENODEV, steps}, {oversized, -EBADMSG, steps}, {too_long, -EBADMSG, steps},
		{bad_lrc, -EBADMSG, steps}, {chained, -ENOTSUP, steps},
		{wait_ok, 0, steps}, {wait_limit, -ETIMEDOUT, steps},
		{off_timeout, -ETIMEDOUT, steps}, {off_active, -EIO, steps}, {off_data, -EIO, steps},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++)
		check(cases[i].fault, cases[i].rc, cases[i].commands, 0);
	/* Truncate at every byte of the final identity frame, through the LRC. */
	for (size_t cut = 0; cut < 13u + script[steps - 1].size; cut++)
		check(truncated, -ETIMEDOUT, steps, cut);
	puts("SEC1210 transport passed");
}
