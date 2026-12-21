/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "usim.h"

#include <errno.h>
#include <string.h>

enum { max_data = 256, status_bytes = 2 };

/* Short case 2 (read) or case 3 (select without FCP) on the basic channel.
 * Limit continuations, including wrong-Le retries, even for an unresponsive card. */
static int exchange(const struct usim_reader *r, const uint8_t *cmd, size_t len, uint8_t *buf)
{
	uint8_t follow[5];
	/* A correction or continuation must never expand a bounded READ BINARY. */
	const size_t limit = len == 5 && cmd[4] ? cmd[4] : max_data;
	size_t used = 0;
	for (int step = 0; step < 8; step++) {
		size_t n = limit + status_bytes - used;
		int rc = r->transmit(r->ctx, cmd, len, buf + used, &n);
		if (rc) return rc < 0 ? rc : -EIO;
		if (n < status_bytes || n > limit + status_bytes - used) return -EBADMSG;
		n -= status_bytes;
		if (len == 5 && cmd[4] && n > cmd[4]) return -EBADMSG;
		uint8_t sw1 = buf[used + n], sw2 = buf[used + n + 1];
		if (sw1 == 0x6c && len == 5 && !n && sw2) {
			/* T=0 cards may supply the exact EF.DIR record size here. */
			if (cmd[4] == sw2 || sw2 > limit - used) return -EBADMSG;
			memmove(follow, cmd, 4);
			follow[4] = sw2;
			cmd = follow;
			continue;
		}
		used += n;
		if (sw1 == 0x61) {
			if ((sw2 ? sw2 : max_data) > limit - used) return -EBADMSG;
			memcpy(follow, (uint8_t[]){0x00, 0xc0, 0x00, 0x00, sw2}, sizeof(follow));
			cmd = follow;
			len = sizeof(follow);
			continue;
		}
		/* 91xx is success with a proactive command pending. Never FETCH it here. */
		if ((sw1 == 0x90 && !sw2) || sw1 == 0x91) return (int)used;
		if (sw1 == 0x69 && (sw2 == 0x82 || sw2 == 0x83 || sw2 == 0x85)) return -EACCES;
		if (sw1 == 0x6a && (sw2 == 0x82 || sw2 == 0x83)) return -ENOENT;
		return -EIO;
	}
	return -EBADMSG;
}

static int select_file(const struct usim_reader *r, uint16_t file, uint8_t *buf)
{
	const uint8_t cmd[] = {0x00, 0xa4, 0x00, 0x0c, 2, file >> 8, file & 0xff};
	return exchange(r, cmd, sizeof(cmd), buf);
}

/* ETSI TS 102 221, table 13.2: one application template per record, AID first.
 * Match RID + application code (TS 101 220), select with the complete AID. */
static int select_usim(const struct usim_reader *r, uint8_t *buf)
{
	static const uint8_t prefix[] = {0xa0, 0x00, 0x00, 0x00, 0x87, 0x10, 0x02};
	int rc = select_file(r, 0x3f00, buf);
	if (rc < 0) return rc;
	rc = select_file(r, 0x2f00, buf);
	if (rc < 0) return rc;
	for (int record = 1; record <= 254; record++) {
		const uint8_t read[] = {0x00, 0xb2, record, 0x04, 0x00};
		int n = exchange(r, read, sizeof(read), buf);
		if (n < 0) return n;
		if (n && buf[0] == 0xff) continue; /* unused record */
		if (n < 5 || buf[0] != 0x61 || buf[1] > 127 || buf[1] + 2 > n || buf[2] != 0x4f ||
		    !buf[3] || buf[3] > 16 || buf[3] + 2 > buf[1]) return -EBADMSG;
		if (buf[3] < sizeof(prefix) || memcmp(buf + 4, prefix, sizeof(prefix))) continue;
		uint8_t select[5 + 16] = {0x00, 0xa4, 0x04, 0x0c, buf[3]};
		memcpy(select + 5, buf + 4, buf[3]);
		return exchange(r, select, 5 + select[4], buf);
	}
	return -ENOENT;
}

/* TS 31.102 section 4.2.2. The count excludes the length byte. The first
 * digit shares a byte with the odd/even flag and mobile identity type. */
static int decode_imsi(const uint8_t *buf, char *out)
{
	if (buf[0] < 4 || buf[0] > 8 || (buf[1] & 7) != 1) return -EBADMSG;
	int count = 2 * buf[0] - ((buf[1] & 8) ? 1 : 2);
	for (int i = 0; i < 15; i++) {
		const int nibble = i + 3;
		int digit = (buf[nibble / 2] >> (4 * (nibble % 2))) & 0xf;
		if (i < count) {
			if (digit > 9) return -EBADMSG;
			out[i] = '0' + digit;
		} else if (digit != 0xf) return -EBADMSG;
	}
	return 0;
}

int usim_read_imsi(const struct usim_reader *r, char imsi[16])
{
	if (!imsi) return -EINVAL;
	memset(imsi, 0, 16);
	if (!r || !r->transmit) return -EINVAL;
	uint8_t buf[max_data + status_bytes];
	int rc = select_usim(r, buf);
	if (rc < 0) return rc;
	rc = select_file(r, 0x6f07, buf);
	if (rc < 0) return rc;
	const uint8_t read[] = {0x00, 0xb0, 0x00, 0x00, 9};
	rc = exchange(r, read, sizeof(read), buf);
	if (rc >= 0) rc = rc == 9 ? decode_imsi(buf, imsi) : -EBADMSG;
	for (size_t i = 0; i < sizeof(buf); i++) ((volatile uint8_t *)buf)[i] = 0;
	if (rc) memset(imsi, 0, 16);
	return rc;
}
