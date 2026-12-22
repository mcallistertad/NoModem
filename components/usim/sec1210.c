/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* SEC1210-URT serial CCID, slot 0. See docs/hard-sim.md for protocol references. */
#include "sec1210.h"
#include "usim.h"

#include <errno.h>
#include <string.h>

enum {
	power_on = 0x62, power_off = 0x63, get_params = 0x6c, xfr_block = 0x6f,
	data_block = 0x80, slot_status = 0x81, parameters = 0x82,
	voltage_1v8 = 3, sync_byte = 3, ack = 6, ctrl_nak = 0x15, header_size = 12,
	max_tpdu = 5 + 255, /* T=0 header plus short Lc data */
};

struct slot {
	const struct sec1210_io *io;
	uint8_t seq;
};

static uint8_t lrc(const uint8_t *b, size_t n)
{
	uint8_t sum = 0;
	while (n--) sum ^= *b++;
	return sum;
}

/* ETSI TS 102 221 sections 6.2, 6.3.3 and 6.9. A card can answer at an
 * unsupported voltage. Require explicit Class C support in the first global
 * TA after T=15. GetParameters determines the active transport protocol. */
static int check_atr(const uint8_t *b, size_t n)
{
	if (n < 2 || (b[0] != 0x3b && b[0] != 0x3f)) return -EBADMSG;
	size_t pos = 2;
	uint8_t format = b[1];
	int tck = 0, classes = -1, offers_t0 = 0;
	for (unsigned i = 1; ; i++) {
		/* Bits 5..7 signal TA, TB and TC respectively. Bit 8 signals TD. */
		if (format & 0x10) {
			if (pos >= n) return -EBADMSG;
			if (i > 2 && (format & 0x0f) == 15 && classes < 0) classes = b[pos];
			pos++;
		}
		if (format & 0x20) pos++;
		if (format & 0x40) pos++;
		if (!(format & 0x80)) break;
		if (pos >= n) return -EBADMSG;
		format = b[pos++];
		if (format & 0x0f) tck = 1;
		else offers_t0 = 1;
	}
	/* Verify historical byte count and TCK before trusting the indication. */
	if (pos + (b[1] & 0x0f) + tck != n || (tck && lrc(b + 1, n - 1))) return -EBADMSG;
	if (!offers_t0 || classes < 0 || !(classes & 0x04)) return -ENOTSUP;
	/* Table 6.1 requires consecutive classes. With C present, A requires
	 * B as well. The top two bits describe clock stop, not voltage. */
	if ((classes & 0x30) || (classes & 3) == 1) return -EBADMSG;
	return 0;
}

/* No command retransmissions. Bound the number of unsolicited events and time
 * extensions. The UART implementation additionally imposes an overall timeout. */
static int receive(struct slot *s, uint8_t op, uint8_t *out, size_t capacity)
{
	const struct sec1210_io *io = s->io;
	const uint8_t expected = op == power_off ? slot_status : op == get_params ? parameters : data_block;
	uint8_t h[header_size], check;
	for (int round = 0; round < 16; round++) {
		int rc = io->read(io->ctx, h, 1);
		if (rc) return rc;
		if (h[0] >= 0x80) continue; /* T=0 wait request */
		if (h[0] == 0x51) {
			/* Consume slot, sequence and error before we request power-off. */
			rc = io->read(io->ctx, h + 1, 3);
			return rc ? rc : -EIO;
		}
		if (h[0] != 0x50 && h[0] != sync_byte) return -EBADMSG;
		rc = io->read(io->ctx, h + 1, 1);
		if (rc) return rc;
		if (h[0] == 0x50) {
			if (h[1] == 3 && op == power_on) continue; /* insertion at startup */
			return -ENODEV; /* removal or replacement */
		}
		if (h[1] == ctrl_nak) {
			/* A serial NAK is exactly SYNC, NAK, LRC. No CCID header. */
			rc = io->read(io->ctx, &check, 1);
			if (rc) return rc;
			return check == (sync_byte ^ ctrl_nak) ? -EIO : -EBADMSG;
		}
		if (h[1] != ack) return -EBADMSG;
		rc = io->read(io->ctx, h + 2, sizeof(h) - 2);
		if (rc) return rc;
		size_t n = h[3] | ((size_t)h[4] << 8);
		if (h[5] || h[6] || n > capacity) return -EBADMSG;
		if (n && (rc = io->read(io->ctx, out, n))) return rc;
		rc = io->read(io->ctx, &check, 1);
		if (rc) return rc;
		/* Finish bounded frames before rejecting a stale response. */
		if (h[2] != expected || h[7] != 0 || h[8] != s->seq) return -EBADMSG;
		if (check != (lrc(h, sizeof(h)) ^ lrc(out, n))) return -EBADMSG;
		const uint8_t status = h[9];
		if ((status & 3) == 2) return -ENODEV;
		if (status == 0x80 && !n) continue; /* time extension with an active card */
		if (expected == slot_status) return status == 1 && !n ? 0 : -EIO;
		if (status != 0) return -EIO; /* command success and active card required */
		if (expected == parameters && h[11] != 0) return -ENOTSUP; /* protocol != T=0 */
		if (expected == data_block && h[11] != 0) return -ENOTSUP; /* chained data */
		return (int)n;
	}
	return -ETIMEDOUT;
}

static int command(struct slot *s, uint8_t op, const uint8_t *data, size_t len,
		   uint8_t *reply, size_t capacity)
{
	uint8_t frame[header_size + max_tpdu + 1] = {sync_byte, ack, op};
	if (len > max_tpdu) return -EINVAL;
	/* CCID dwLength is little endian, including the five-byte T=0 header. */
	frame[3] = (uint8_t)len;
	frame[4] = (uint8_t)(len >> 8);
	frame[8] = ++s->seq;
	if (op == power_on) frame[9] = voltage_1v8;
	if (len) memcpy(frame + header_size, data, len);
	frame[header_size + len] = lrc(frame, header_size + len);
	int rc = s->io->write(s->io->ctx, frame, header_size + len + 1);
	if (rc) return rc;
	return receive(s, op, reply, capacity);
}

static int transmit(void *ctx, const uint8_t *cmd, size_t len, uint8_t *reply, size_t *reply_len)
{
	/* The probe uses only short cases 2 and 3, identical on the T=0 wire. */
	if (len < 5 || (len != 5 && len != 5U + cmd[4])) return -ENOTSUP;
	int n = command(ctx, xfr_block, cmd, len, reply, *reply_len);
	if (n < 0) return n;
	*reply_len = n;
	return 0;
}

int sec1210_read_imsi(const struct sec1210_io *io, char imsi[16])
{
	if (!imsi) return -EINVAL;
	memset(imsi, 0, 16);
	if (!io || !io->read || !io->write) return -EINVAL;
	struct slot slot = {.io = io};
	const struct usim_reader reader = {.ctx = &slot, .transmit = transmit};
	uint8_t buf[33];
	int rc = command(&slot, power_on, NULL, 0, buf, sizeof(buf));
	if (rc >= 0) rc = check_atr(buf, rc);
	if (!rc) {
		/* CCID 6.2.3. T=0 convention must agree with the ATR's TS.
		 * Reject reserved bits and invalid clock-stop modes before SELECT. */
		uint8_t convention = buf[0] == 0x3f ? 2 : 0;
		rc = command(&slot, get_params, NULL, 0, buf, sizeof(buf));
		if (rc >= 0) {
			if (rc != 5 || buf[1] != convention || buf[4] > 3) rc = -EBADMSG;
			else rc = usim_read_imsi(&reader, imsi);
		}
	}
	if (io->begin_cleanup) io->begin_cleanup(io->ctx);
	int off = command(&slot, power_off, NULL, 0, buf, sizeof(buf));
	if (!rc) rc = off;
	if (rc) memset(imsi, 0, 16);
	return rc;
}
