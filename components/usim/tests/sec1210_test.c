/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From components/usim: cc -std=c11 -Itests/fakes -Iinclude tests/sec1210_test.c sec1210.c usim.c -o sec1210_test && ./sec1210_test */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../../../apps/usim_probe/main/main.c"

/* Synthetic slot 0. Check each outgoing UART frame before queuing the reply. */
struct step {
	uint8_t type, arg, len, data[12], size, reply[17];
};
#define AID 0xa0, 0, 0, 0, 0x87, 0x10, 2
static const struct step script[] = {
	/* ETSI TS 102 221 Annex D example 1, adapted for classes B+C (TA3=46, TCK=33). */
	{0x62, 3, 0, {0}, 14, {0x3b, 0x97, 0x95, 0x80, 0x1f, 0x46, 0x80, 0x31, 0xa0, 0x73, 0xbe, 0x21, 0x15, 0x33}},
	{0x6c, 0, 0, {0}, 5, {0x11, 0, 0, 10, 0}}, /* T=0 */
	{0x6f, 0, 7, {0, 0xa4, 0, 0x0c, 2, 0x3f, 0}, 2, {0x90, 0}},
	{0x6f, 0, 7, {0, 0xa4, 0, 0x0c, 2, 0x2f, 0}, 2, {0x90, 0}},
	/* T=0 reports the actual EF.DIR record length before returning its data. */
	{0x6f, 0, 5, {0, 0xb2, 1, 4, 0}, 2, {0x6c, 11}},
	{0x6f, 0, 5, {0, 0xb2, 1, 4, 11}, 13, {0x61, 9, 0x4f, 7, AID, 0x90, 0}},
	{0x6f, 0, 12, {0, 0xa4, 4, 0x0c, 7, AID}, 2, {0x90, 0}},
	{0x6f, 0, 7, {0, 0xa4, 0, 0x0c, 2, 0x6f, 7}, 2, {0x90, 0}},
	{0x6f, 0, 5, {0, 0xb0, 0, 0, 9}, 11, {8, 9, 0x10, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0x90, 0}},
};
enum { steps = sizeof(script) / sizeof(script[0]) };
enum fault {
	normal, no_answer, bad_ts, one_byte_atr, short_atr, missing_td, missing_ta, bad_tck,
	no_class, no_global_ta, class_b, class_c, class_ac, class_rfu, early_ta, repeated_ta,
	multi_atr, multi_b, t1_only, t1, short_params,
	wrong_convention, reserved_bits, bad_clock_stop,
	write_error, removed, replaced, hw_error, short_hw, bad_sync, bad_ctrl, nak, bad_nak, short_nak,
	wrong_type, wrong_seq, wrong_slot,
	failed, no_card, oversized, high_length, too_long, bad_lrc, chained, wait_removed, wait_data, wait_limit, wait_ok,
	off_timeout, off_active, off_data, truncated
};
struct port {
	enum fault fault;
	int next, off, cleanup;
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

static void check_cleanup(void *ctx)
{
	struct port *port = ctx;
	assert(!port->off && !port->cleanup);
	port->cleanup = 1;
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
		case short_atr: s.reply[1] = 0x98; break; /* Missing historical byte */
		case missing_td: s.size = 4; break;
		case missing_ta: s.size = 5; break;
		case no_class: s.size = 2; s.reply[1] = 0; break; /* Valid generic ATR */
		case no_global_ta: /* T=0 and T=15 without a class declaration. */
			s.size = 5;
			memcpy(s.reply, (uint8_t[]){0x3b, 0x80, 0x80, 0x0f, 0x0f}, s.size);
			break;
		case class_b:
		case bad_tck:
			s.reply[5] = 0x42; /* Annex D example 1, 3 V only. */
			if (fault == class_b) s.reply[13] = 0x37; /* Otherwise stale TCK. */
			break;
		case class_c:
			/* Extra guard time byte TC1 before TD1. */
			s.size = 7;
			memcpy(s.reply, (uint8_t[]){0x3b, 0xc0, 0, 0x80, 0x1f, 0x44, 0x1b}, s.size);
			break;
		case class_ac:
		case class_rfu:
			s.reply[5] = fault == class_ac ? 0x45 : 0x54;
			s.reply[13] = lrc(s.reply + 1, 12);
			break;
		case t1_only:
			s.size = 6;
			memcpy(s.reply, (uint8_t[]){0x3b, 0x80, 0x81, 0x1f, 0x44, 0x5a}, s.size);
			break;
		case early_ta: /* A TA2 cannot declare voltage classes. */
			s.size = 5;
			memcpy(s.reply, (uint8_t[]){0x3b, 0x80, 0x1f, 0x46, 0xd9}, s.size);
			break;
		case repeated_ta: /* A later TA cannot override the first global TA. */
			s.size = 8;
			memcpy(s.reply, (uint8_t[]){0x3b, 0x80, 0x80, 0x9f, 0x42, 0x1f, 0x46, 0x84}, s.size);
			break;
		case multi_atr:
		case multi_b:
			/* Annex D example 2, inverse convention. TA3=FE is the T=1 IFSC,
			 * not the voltage byte. Only TA4 following TD3=1F declares the classes. */
			s.size = 17;
			memcpy(s.reply, (uint8_t[]){0x3f, 0x97, 0x95, 0x80, 0xb1, 0xfe, 0, 0x1f, 0x42,
						   0x80, 0x31, 0xa0, 0x73, 0xbe, 0x21, 0x17, 0x7a}, s.size);
			if (fault == multi_atr) { s.reply[8] = 0x46; s.reply[16] = 0x7e; }
			break;
		default: break;
		}
	}
	if (s.type == 0x6c && fault == short_params) s.size--;
	if (s.type == 0x6c && fault == multi_atr) s.reply[1] = 2; /* Inverse convention. */
	if (s.type == 0x6c && fault == wrong_convention) s.reply[1] = 2;
	if (s.type == 0x6c && fault == reserved_bits) s.reply[1] = 1;
	if (s.type == 0x6c && fault == bad_clock_stop) s.reply[4] = 4;
	if (port->off && fault == off_timeout) return 0;
	if (port->off && fault == off_data) s.size = 1;
	if (last) {
		switch (fault) {
		case write_error: return -EIO;
		case hw_error:
		case short_hw:
			memcpy(r, (uint8_t[]){0x51, 0, p[8], 1}, 4);
			port->size += fault == hw_error ? 4 : 1;
			return 0;
		case nak:
		case bad_nak:
		case short_nak:
			memcpy(r, (uint8_t[]){3, 0x15, 0x16}, 3);
			if (fault == bad_nak) r[2] ^= 1;
			port->size += fault == short_nak ? 2 : 3;
			return 0;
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
			uint8_t wait[] = {3, 6, 0x80, 0, 0, 0, 0, 0, p[8], 0x80, 1, 0, 0};
			if (fault == wait_removed) wait[9] |= 2;
			wait[12] = lrc(wait, 12);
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
		case bad_ctrl: r[1] = 0x14; break;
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

static int checked_send(void *ctx, const uint8_t *p, size_t n)
{
	struct port *port = ctx;
	assert(port->cleanup == (p[2] == 0x63));
	return send_frame(ctx, p, n);
}

static void check(enum fault fault, int expected, int commands, size_t cut)
{
	struct port port = {.fault = fault, .cut = cut};
	const struct sec1210_io io = {.ctx = &port, .write = fault == normal ? send_frame : checked_send,
				      .read = recv_bytes, .begin_cleanup = fault == normal ? NULL : check_cleanup};
	char imsi[16];
	memset(imsi, 'X', sizeof(imsi));
	int rc = sec1210_read_imsi(&io, imsi);
	if (rc != expected) fprintf(stderr, "UART case %d, cut %zu, expected %d, got %d\n", fault, cut, expected, rc);
	assert(rc == expected && port.off && port.next == commands);
	/* Complete errors must leave the subsequent power-off reply readable. */
	if (fault == hw_error || fault == nak || fault == bad_nak || fault == wrong_type ||
	    fault == wrong_seq || fault == wrong_slot) assert(port.pos == port.size);
	if (!rc) assert(!memcmp(imsi, "001010123456789", sizeof(imsi)) && port.pos == port.size);
	else assert(!memcmp(imsi, (char[16]){0}, sizeof(imsi)));
}

/* Run the same reader through the actual probe and both transport layers.
 * The fake UART only allows reads after the last byte has left the FIFO. */
static struct port wire;
static TickType_t now;
static int pending, held;

TickType_t xTaskGetTickCount(void) { return now; }
void vTaskDelay(TickType_t ticks) { now += ticks; }
int uart_driver_install(int u, int r, int t, int q, void *p, int f)
{
	assert(u == 1 && r == 1024 && !t && !q && !p && !f);
	return ESP_OK;
}
int uart_set_pin(int u, int t, int r, int c, int d)
{
	assert(u == 1 && t == 4 && r == 5 && c == -1 && d == -1);
	return ESP_OK;
}
int uart_param_config(int u, const uart_config_t *c) { assert(u == 1 && c->baud_rate == 115200); return ESP_OK; }
int uart_flush_input(int u) { assert(u == 1); return ESP_OK; }
int uart_driver_delete(int u) { assert(u == 1 && held); return ESP_OK; }
int gpio_config(const gpio_config_t *cfg) { assert(cfg->pin_bit_mask == (1ULL << 6)); return ESP_OK; }
int gpio_set_level(int pin, uint32_t level)
{
	assert(pin == 6 && !pending);
	held = level;
	return ESP_OK;
}

int uart_tx_chars(int u, const char *src, uint32_t n)
{
	assert(u == 1 && !held && !pending && wire.pos == wire.size);
	pending = 1;
	int rc = send_frame(&wire, (const uint8_t *)src, n);
	assert(!rc);
	return (int)n;
}

esp_err_t uart_wait_tx_done(int u, uint32_t ticks)
{
	assert(u == 1 && pending && ticks);
	if (wire.off) assert(ticks == pdMS_TO_TICKS(250));
	pending = 0;
	now++;
	return ESP_OK;
}

int uart_read_bytes(int u, void *dst, uint32_t n, TickType_t wait)
{
	assert(u == 1 && !pending && !held && n == 1 && wait);
	if (!recv_bytes(&wire, dst, n)) return 1;
	now += wait; /* Consume the entire deadline on silence. */
	return 0;
}

static void check_probe(enum fault fault, int expected, int commands)
{
	wire = (struct port){.fault = fault};
	now = UINT32_MAX - 25;
	int rc = probe(4, 5, 6);
	assert(rc == expected && wire.next == commands);
	assert(wire.off && held && !pending && wire.pos == wire.size);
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
		{missing_td, -EBADMSG, 1}, {missing_ta, -EBADMSG, 1}, {bad_tck, -EBADMSG, 1},
		{no_class, -ENOTSUP, 1}, {class_b, -ENOTSUP, 1}, {class_c, 0, steps},
		{no_global_ta, -ENOTSUP, 1},
		{class_ac, -EBADMSG, 1}, {class_rfu, -EBADMSG, 1},
		{early_ta, -ENOTSUP, 1}, {repeated_ta, -ENOTSUP, 1},
		{multi_atr, 0, steps}, {multi_b, -ENOTSUP, 1},
		{t1_only, -ENOTSUP, 1}, {wrong_convention, -EBADMSG, 2},
		{reserved_bits, -EBADMSG, 2}, {bad_clock_stop, -EBADMSG, 2},
		{t1, -ENOTSUP, 2}, {short_params, -EBADMSG, 2}, {write_error, -EIO, steps},
		{removed, -ENODEV, steps}, {replaced, -ENODEV, steps}, {hw_error, -EIO, steps},
		{short_hw, -ETIMEDOUT, steps}, {short_nak, -ETIMEDOUT, steps},
		{bad_ctrl, -EBADMSG, steps}, {bad_nak, -EBADMSG, steps},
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
	check_probe(normal, 0, steps);
	check_probe(class_b, -ENOTSUP, 1);
	check_probe(no_class, -ENOTSUP, 1);
	check_probe(bad_tck, -EBADMSG, 1);
	check_probe(t1, -ENOTSUP, 2);
	check_probe(no_answer, -ETIMEDOUT, 1);
	check_probe(hw_error, -EIO, steps);
	check_probe(nak, -EIO, steps);
	check_probe(off_timeout, -ETIMEDOUT, steps);
	puts("SEC1210 transport passed");
}
