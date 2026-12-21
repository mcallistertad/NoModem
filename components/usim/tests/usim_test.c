/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From components/usim: cc -std=c11 -Iinclude tests/usim_test.c usim.c -o usim_test && ./usim_test */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "usim.h"

/* Synthetic card. Each test ends at the indicated exchange, with its own reply. */
enum { mf, dir, read_dir, corrected, unused, usim, select_aid, select_imsi, read_imsi, get_response };
struct step {
	const uint8_t *cmd;
	size_t cmd_len;
	const uint8_t *reply;
	size_t reply_len;
};
#define BYTES(...) ((const uint8_t[]){__VA_ARGS__})
#define STEP(cmd, reply) {cmd, sizeof(cmd), reply, sizeof(reply)}
#define OK BYTES(0x90, 0x00)
#define AID 0xa0, 0, 0, 0, 0x87, 0x10, 0x02, 0xab, 0xcd

static const struct step steps[] = {
	[mf] = STEP(BYTES(0, 0xa4, 0, 0x0c, 2, 0x3f, 0), OK),
	[dir] = STEP(BYTES(0, 0xa4, 0, 0x0c, 2, 0x2f, 0), OK),
	[read_dir] = STEP(BYTES(0, 0xb2, 1, 4, 0), BYTES(0x6c, 14)),
	/* Skip ISIM and an unused record, then select the entire USIM AID including its suffix. */
	[corrected] = STEP(BYTES(0, 0xb2, 1, 4, 14),
			   BYTES(0x61, 9, 0x4f, 7, 0xa0, 0, 0, 0, 0x87, 0x10, 4, 0xff, 0xff, 0xff, 0x90, 0)),
	[unused] = STEP(BYTES(0, 0xb2, 2, 4, 0),
			BYTES(0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x90, 0)),
	[usim] = STEP(BYTES(0, 0xb2, 3, 4, 0), BYTES(0x61, 11, 0x4f, 9, AID, 0xff, 0x90, 0)),
	[select_aid] = STEP(BYTES(0, 0xa4, 4, 0x0c, 9, AID), OK),
	[select_imsi] = STEP(BYTES(0, 0xa4, 0, 0x0c, 2, 0x6f, 7), OK),
	[read_imsi] = STEP(BYTES(0, 0xb0, 0, 0, 9), BYTES(8, 0x09, 0x10, 0x10, 0x61, 5)),
	[get_response] = STEP(BYTES(0, 0xc0, 0, 0, 5), OK),
};

struct card {
	size_t next, last;
	const uint8_t *reply;
	size_t len;
};

static int transmit(void *ctx, const uint8_t *cmd, size_t len, uint8_t *out, size_t *n)
{
	struct card *card = ctx;
	assert(card->next <= card->last); /* No extra commands, especially PIN retries. */
	struct step s = steps[card->next];
	assert(len == s.cmd_len && !memcmp(cmd, s.cmd, len));
	if (card->next++ == card->last) {
		s.reply = card->reply;
		s.reply_len = card->len;
	}
	if (!s.reply) return -ETIMEDOUT;
	assert(*n >= s.reply_len);
	memcpy(out, s.reply, s.reply_len);
	*n = s.reply_len;
	return 0;
}

static void check(size_t last, const uint8_t *reply, size_t len, int expected, const char *digits)
{
	struct card card = {.last = last, .reply = reply, .len = len};
	const struct usim_reader reader = {.ctx = &card, .transmit = transmit};
	char out[16];
	memset(out, 'X', sizeof(out));
	assert(usim_read_imsi(&reader, out) == expected);
	assert(card.next == last + 1);
	if (expected == 0) assert(!strncmp(out, digits, sizeof(out)));
	else assert(!memcmp(out, (char[16]){0}, sizeof(out)));
}

#define FAIL(last, reply, err) check(last, reply, sizeof(reply), err, NULL)

int main(void)
{
	const uint8_t tail[] = {0x32, 0x54, 0x76, 0x98, 0x10, 0x91, 0x12};
	check(get_response, tail, sizeof(tail), 0, "001012345678901");
	const uint8_t even[] = {6, 0x01, 0x10, 0x10, 0x32, 0x54, 0xf6, 0xff, 0xff, 0x90, 0};
	check(read_imsi, even, sizeof(even), 0, "0010123456");

	FAIL(dir, BYTES(0x6a, 0x82), -ENOENT);
	FAIL(usim, BYTES(0x6a, 0x83), -ENOENT);
	FAIL(corrected, BYTES(0x6c, 14), -EBADMSG);
	FAIL(read_dir, BYTES(0x61, 11, 0x4f, 9, 0xa0, 0x90, 0), -EBADMSG);
	FAIL(read_dir, BYTES(0x61, 3, 0x4f, 9, AID, 0x90, 0), -EBADMSG);
	FAIL(read_imsi, BYTES(0x69, 0x82), -EACCES);
	FAIL(read_imsi, BYTES(0x69, 0x83), -EACCES);
	FAIL(read_imsi, BYTES(0x62, 0x82), -EIO);
	FAIL(read_imsi, BYTES(0x90), -EBADMSG);
	FAIL(read_imsi, BYTES(8, 0x09, 0x90, 0), -EBADMSG);
	check(get_response, NULL, 0, -ETIMEDOUT, NULL);

	/* Length, identity type, late invalid digit and even/unused filler errors. */
	uint8_t bad[sizeof(even)];
	const uint8_t corrupt[][2] = {{0, 9}, {1, 0x02}, {6, 0xfa}, {6, 0x06}, {8, 0xfe}};
	for (size_t i = 0; i < sizeof(corrupt) / sizeof(corrupt[0]); i++) {
		memcpy(bad, even, sizeof(bad));
		bad[corrupt[i][0]] = corrupt[i][1];
		FAIL(read_imsi, bad, -EBADMSG);
	}
	puts("USIM card exchange passed");
}
