/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Exercise private framing without adding a public raw-command API to the probe. */
#include <assert.h>
#include <stdio.h>
#include "../sec1210.c"

struct capture {
	unsigned writes;
	size_t len;
	uint8_t frame[273];
};

static int save(void *ctx, const uint8_t *p, size_t n)
{
	struct capture *c = ctx;
	assert(n <= sizeof(c->frame));
	c->writes++;
	c->len = n;
	memcpy(c->frame, p, n);
	return -ECANCELED; /* Stop after serialization. No card or receiver. */
}

int main(void)
{
	struct capture c = {0};
	const struct sec1210_io io = {.ctx = &c, .write = save};
	struct slot slot = {.io = &io};
	uint8_t payload[261] = {0}, out[2];
	size_t capacity = sizeof(out);
	for (size_t i = 5; i < sizeof(payload); i++) payload[i] = (uint8_t)i;

	/* All short lengths, including the 39-byte case and the 255/256 boundary. */
	for (size_t n = 5; n <= 260; n++) {
		payload[4] = (uint8_t)(n - 5);
		assert(transmit(&slot, payload, n, out, &capacity) == -ECANCELED);
		assert(c.writes == n - 4 && c.len == 13 + n);
		assert(c.frame[0] == 3 && c.frame[1] == 6 && c.frame[2] == 0x6f);
		assert(c.frame[3] + 256u * c.frame[4] == n && !c.frame[5] && !c.frame[6]);
		assert(!c.frame[7] && c.frame[8] == (uint8_t)c.writes);
		assert(!c.frame[9] && !c.frame[10] && !c.frame[11]);
		assert(!memcmp(c.frame + 12, payload, n));
		uint8_t sum = 0;
		for (size_t i = 0; i < c.len; i++) sum ^= c.frame[i];
		assert(!sum);
	}

	/* A short header, inconsistent Lc and extra Le must never reach UART. */
	assert(transmit(&slot, payload, 4, out, &capacity) == -ENOTSUP);
	assert(transmit(&slot, payload, 39, out, &capacity) == -ENOTSUP);
	assert(transmit(&slot, payload, 261, out, &capacity) == -ENOTSUP);
	assert(command(&slot, xfr_block, payload, 261, out, capacity) == -EINVAL);
	assert(c.writes == 256);
	puts("T=0 short command framing passed");
}
