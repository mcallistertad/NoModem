/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From components/usim: cc -std=c11 -Iinclude tests/usim_test.c usim.c -o usim_test && ./usim_test */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "usim.h"

/* Synthetic card. Every command, including retries, must match the script. */
enum { mf, dir, read_dir, corrected, unused, usim, select_aid, select_imsi, read_imsi, get_response };
struct step {
	const uint8_t *cmd;
	size_t cmd_len;
	const uint8_t *reply;
	size_t reply_len;
	int error;
};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define BYTES(...) ((const uint8_t[]){__VA_ARGS__})
#define STEP(cmd, reply) {cmd, sizeof(cmd), reply, sizeof(reply), 0}
#define OK BYTES(0x90, 0x00)
#define AID 0xa0, 0, 0, 0, 0x87, 0x10, 0x02, 0xab, 0xcd
#define FULL_AID AID, 1, 2, 3, 4, 5, 6, 7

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
	const struct step *next;
	size_t remaining;
};

static int transmit(void *ctx, const uint8_t *cmd, size_t len, uint8_t *out, size_t *n)
{
	struct card *card = ctx;
	assert(card->remaining); /* No extra commands, especially PIN retries. */
	const struct step *s = card->next++;
	card->remaining--;
	assert(len == s->cmd_len && !memcmp(cmd, s->cmd, len));
	if (s->error) return s->error;
	/* A broken reader can report more bytes than fit. Never write past the buffer. */
	if (s->reply_len <= *n) memcpy(out, s->reply, s->reply_len);
	*n = s->reply_len;
	return 0;
}

static void run(const struct step *script, size_t count, int expected, const char *digits)
{
	struct card card = {.next = script, .remaining = count};
	const struct usim_reader reader = {.ctx = &card, .transmit = transmit};
	char out[16];
	memset(out, 'X', sizeof(out));
	assert(usim_read_imsi(&reader, out) == expected);
	assert(!card.remaining);
	if (expected == 0) assert(!strncmp(out, digits, sizeof(out)));
	else assert(!memcmp(out, (char[16]){0}, sizeof(out)));
}

/* Run the common path only through 'last', replacing its final response. */
static void check(size_t last, const uint8_t *reply, size_t len, int expected, const char *digits)
{
	struct step script[COUNT(steps)];
	memcpy(script, steps, sizeof(steps));
	script[last].reply = reply;
	script[last].reply_len = len;
	run(script, last + 1, expected, digits);
}

#define FAIL(last, reply, err) check(last, reply, sizeof(reply), err, NULL)

static void identity_test(void)
{
	const uint8_t tail[] = {0x32, 0x54, 0x76, 0x98, 0x10, 0x91, 0x12};
	check(get_response, tail, sizeof(tail), 0, "001012345678901");
	const uint8_t even[] = {6, 0x01, 0x10, 0x10, 0x32, 0x54, 0xf6, 0xff, 0xff, 0x90, 0};
	check(read_imsi, even, sizeof(even), 0, "0010123456");

	const uint8_t shortest[] = {4, 0x21, 0x43, 0x65, 0xf7, 0xff, 0xff, 0xff, 0xff, 0x90, 0};
	check(read_imsi, shortest, sizeof(shortest), 0, "234567");
	FAIL(select_imsi, BYTES(0x6a, 0x82), -ENOENT);
	FAIL(select_aid, BYTES(0x69, 0x85), -EACCES);
	FAIL(read_imsi, BYTES(0x69, 0x82), -EACCES);
	FAIL(read_imsi, BYTES(0x69, 0x83), -EACCES);
	FAIL(read_imsi, BYTES(0x69, 0x86), -EIO);
	FAIL(read_imsi, BYTES(0x6a, 0x86), -EIO);
	FAIL(read_imsi, BYTES(0x90, 0x01), -EIO);
	FAIL(read_imsi, BYTES(0x62, 0x82), -EIO);
	FAIL(read_imsi, OK, -EBADMSG);
	FAIL(read_imsi, BYTES(8, 0x09, 0x90, 0), -EBADMSG);

	/* Length, type, parity, invalid digits and even/unused filler errors. */
	uint8_t bad[sizeof(even)];
	const uint8_t corrupt[][2] = {
		{0, 3}, {0, 9}, {1, 0x02}, {1, 0x09}, {1, 0xa1}, {6, 0xfa}, {6, 0x06}, {8, 0xfe},
	};
	for (size_t i = 0; i < COUNT(corrupt); i++) {
		memcpy(bad, even, sizeof(bad));
		bad[corrupt[i][0]] = corrupt[i][1];
		FAIL(read_imsi, bad, -EBADMSG);
	}

	/* A non-decimal digit in any position must fail without leaving even a
	 * partial identity behind. Start with a valid 15-digit encoding. */
	for (int pos = 3; pos < 18; pos++) {
		for (int digit = 10; digit <= 15; digit++) {
			memcpy(bad, BYTES(8, 9, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10, 0x90, 0), sizeof(bad));
			int shift = (pos % 2) * 4;
			bad[pos / 2] = (bad[pos / 2] & ~(15 << shift)) | (digit << shift);
			FAIL(read_imsi, bad, -EBADMSG);
		}
	}
}

static void directory_test(void)
{
	FAIL(mf, BYTES(0x6a, 0x82), -ENOENT);
	FAIL(dir, BYTES(0x6a, 0x82), -ENOENT);
	FAIL(usim, BYTES(0x6a, 0x83), -ENOENT);
	FAIL(read_dir, OK, -EBADMSG);
	FAIL(read_dir, BYTES(0x62, 3, 0x4f, 1, 1, 0x90, 0), -EBADMSG);
	FAIL(read_dir, BYTES(0x61, 128, 0x4f, 1, 1, 0x90, 0), -EBADMSG);
	FAIL(read_dir, BYTES(0x61, 3, 0x50, 1, 1, 0x90, 0), -EBADMSG);
	FAIL(read_dir, BYTES(0x61, 3, 0x4f, 0, 0xff, 0x90, 0), -EBADMSG);
	FAIL(read_dir, BYTES(0x61, 11, 0x4f, 9, 0xa0, 0x90, 0), -EBADMSG);
	FAIL(read_dir, BYTES(0x61, 3, 0x4f, 9, AID, 0x90, 0), -EBADMSG);
	FAIL(read_dir, BYTES(0x61, 19, 0x4f, 17, AID, 1, 2, 3, 4, 5, 6, 7, 8, 0x90, 0), -EBADMSG);
	/* A short, well-formed identifier is not a USIM prefix match. */
	const struct step other[] = {
		steps[mf], steps[dir],
		STEP(BYTES(0, 0xb2, 1, 4, 0), BYTES(0x61, 3, 0x4f, 1, 0xa0, 0x90, 0)),
		STEP(BYTES(0, 0xb2, 2, 4, 0), BYTES(0x6a, 0x83)),
	};
	run(other, COUNT(other), -ENOENT, NULL);

	/* A card returning empty records forever must stop at record 254. */
	struct step empty[2 + 254] = {steps[mf], steps[dir]};
	uint8_t cmds[254][5];
	for (size_t i = 0; i < COUNT(cmds); i++) {
		memcpy(cmds[i], BYTES(0, 0xb2, i + 1, 4, 0), sizeof(cmds[i]));
		empty[i + 2] = steps[unused];
		empty[i + 2].cmd = cmds[i];
	}
	run(empty, COUNT(empty), -ENOENT, NULL);
}

static void continuation_test(void)
{
	/* 6100 requests 256 bytes. Correct GET RESPONSE, then select the maximum
	 * length AID without including the label that follows it. */
	const struct step sequence[] = {
		steps[mf], steps[dir],
		STEP(BYTES(0, 0xb2, 1, 4, 0), BYTES(0x61, 0)),
		STEP(BYTES(0, 0xc0, 0, 0, 0), BYTES(0x6c, 23)),
		STEP(BYTES(0, 0xc0, 0, 0, 23), BYTES(0x61, 21, 0x4f, 16, FULL_AID, 0x50, 1, 'X', 0x90, 0)),
		STEP(BYTES(0, 0xa4, 4, 0x0c, 16, FULL_AID), OK),
		steps[select_imsi],
		STEP(BYTES(0, 0xb0, 0, 0, 9), BYTES(8, 9, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10, 0x90, 0)),
	};
	run(sequence, COUNT(sequence), 0, "001012345678901");

	FAIL(corrected, BYTES(0x6c, 14), -EBADMSG); /* already corrected */
	FAIL(read_dir, BYTES(0x6c, 0), -EIO);
	FAIL(mf, BYTES(0x6c, 5), -EIO); /* SELECT has no Le to correct */
	FAIL(read_dir, BYTES(0x01, 0x6c, 5), -EIO);
	FAIL(read_dir, BYTES(0x61, 0x61, 0), -EBADMSG); /* 1 + 256 */
	FAIL(get_response, BYTES(0x61, 253), -EBADMSG); /* 4 + 253 */

	/* Alternating lengths never repeat the current Le. Enforce the total cap. */
	const struct step larger = STEP(BYTES(0, 0xb2, 1, 4, 14), BYTES(0x6c, 15));
	const struct step smaller = STEP(BYTES(0, 0xb2, 1, 4, 15), BYTES(0x6c, 14));
	const struct step loop[] = {
		steps[mf], steps[dir], steps[read_dir], larger, smaller, larger, smaller, larger, smaller, larger,
	};
	run(loop, COUNT(loop), -EBADMSG, NULL);
}

static void read_limit_test(void)
{
	/* Reject attempts to read past EF.IMSI before issuing another command. */
	FAIL(read_imsi, BYTES(0x6c, 10), -EBADMSG);
	FAIL(read_imsi, BYTES(8, 9, 0x10, 0x10, 0x61, 6), -EBADMSG);

	/* Nine bytes altogether, but the second fragment exceeds its own Le. */
	struct step script[COUNT(steps)];
	memcpy(script, steps, sizeof(steps));
	script[read_imsi] = (struct step)STEP(BYTES(0, 0xb0, 0, 0, 9), BYTES(8, 9, 0x10, 0x10, 0x61, 4));
	script[get_response] = (struct step)STEP(BYTES(0, 0xc0, 0, 0, 4), BYTES(0x32, 0x54, 0x76, 0x98, 0x10, 0x90, 0));
	run(script, COUNT(script), -EBADMSG, NULL);
}

static void reader_test(void)
{
	char out[16];
	memset(out, 'X', sizeof(out));
	assert(usim_read_imsi(NULL, out) == -EINVAL && !memcmp(out, (char[16]){0}, sizeof(out)));
	memset(out, 'X', sizeof(out));
	assert(usim_read_imsi(&(struct usim_reader){0}, out) == -EINVAL && !memcmp(out, (char[16]){0}, sizeof(out)));
	assert(usim_read_imsi(&(struct usim_reader){.transmit = transmit}, NULL) == -EINVAL);

	FAIL(read_imsi, BYTES(0x90), -EBADMSG);
	const uint8_t oversized[8] = {0}; /* only five data bytes and two status bytes left */
	FAIL(get_response, oversized, -EBADMSG);
	struct step script[COUNT(steps)];
	memcpy(script, steps, sizeof(steps));
	script[get_response].error = -ETIMEDOUT;
	run(script, COUNT(script), -ETIMEDOUT, NULL);
	script[get_response].error = 1;
	run(script, COUNT(script), -EIO, NULL);
}

int main(void)
{
	identity_test();
	directory_test();
	continuation_test();
	reader_test();
	read_limit_test();
	puts("USIM card exchange passed");
}
