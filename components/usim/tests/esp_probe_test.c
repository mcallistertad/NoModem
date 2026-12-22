/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From components/usim: cc -std=c11 -Itests/fakes -Iinclude tests/esp_probe_test.c -o esp_probe_test */
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int capture_line(const char *line);
#define puts capture_line
#include "../../../apps/usim_probe/main/main.c"
#undef puts

/* Each mock must run in this order, including both delays and the final reset.
 * A failed setup step skips the rest of setup, but still releases owned resources. */
enum stage {
	install = 1, configure, pins, assert_reset, output, delay_high, flush, release_reset,
	delay_low, card, hold_reset, uninstall, done,
};
struct transfer {
	TickType_t start, budget, drain_ticks, byte_ticks;
	unsigned len, sent, fifo;
	int writes, drains, bad_write, bad_count, reads, second_read;
	esp_err_t drain_result;
};
static struct fixture {
	enum stage next, fail;
	TickType_t now;
	int tx, rx, rst, result;
	struct transfer request, off, *active;
	uint8_t frame[273]; /* 260-byte command and 13 bytes of UART framing */
	char line[96];
} sim;

static void init(void)
{
	/* With the two 100ms delays the tick counter wraps during the first read. */
	sim = (struct fixture){.next = install, .now = UINT32_MAX - 21,
			       .tx = CONFIG_USIM_TX_GPIO, .rx = CONFIG_USIM_RX_GPIO, .rst = CONFIG_USIM_RST_GPIO,
			       .request = {.budget = 500, .len = sizeof(sim.frame), .fifo = 128,
					   .byte_ticks = 10, .second_read = 1},
			       .off = {.budget = 25, .len = 13, .fifo = 128, .byte_ticks = 1, .second_read = 1}};
	for (size_t i = 0; i < sizeof(sim.frame); i++) sim.frame[i] = (uint8_t)i;
}

static int step(enum stage stage)
{
	assert(sim.next == stage);
	sim.next++;
	if (stage != sim.fail) return ESP_OK;
	if (stage == install || stage == uninstall) sim.next = done;
	else sim.next = stage == release_reset ? hold_reset : uninstall;
	return ESP_FAIL;
}

int uart_driver_install(int uart, int rx, int tx, int queue_size, void *queue, int flags)
{
	assert(uart == UART_NUM_1 && rx == 1024 && !tx && !queue_size && !queue && !flags);
	return step(install);
}

int uart_param_config(int uart, const uart_config_t *cfg)
{
	assert(uart == UART_NUM_1 && cfg->baud_rate == 115200 && cfg->data_bits == UART_DATA_8_BITS);
	assert(cfg->parity == UART_PARITY_DISABLE && cfg->stop_bits == UART_STOP_BITS_1);
	assert(cfg->flow_ctrl == UART_HW_FLOWCTRL_DISABLE && cfg->source_clk == UART_SCLK_DEFAULT);
	return step(configure);
}

int uart_set_pin(int uart, int tx, int rx, int rts, int cts)
{
	assert(uart == UART_NUM_1 && tx == sim.tx && rx == sim.rx);
	assert(rts == UART_PIN_NO_CHANGE && cts == UART_PIN_NO_CHANGE);
	return step(pins);
}

int gpio_set_level(int pin, uint32_t level)
{
	assert(pin == sim.rst && level <= 1);
	if (!level) return step(release_reset);
	if (sim.active) assert(sim.active == &sim.off && sim.off.writes && sim.off.writes == sim.off.drains);
	return step(sim.next == hold_reset ? hold_reset : assert_reset);
}

int gpio_config(const gpio_config_t *cfg)
{
	assert(cfg->pin_bit_mask == (1ULL << sim.rst) && cfg->mode == GPIO_MODE_OUTPUT);
	return step(output);
}

TickType_t xTaskGetTickCount(void) { return sim.now; }

void vTaskDelay(TickType_t ticks)
{
	assert(ticks == 10);
	step(sim.next == delay_high ? delay_high : delay_low);
	sim.now += ticks;
}

int uart_flush_input(int uart)
{
	assert(uart == UART_NUM_1);
	return step(flush);
}

int uart_driver_delete(int uart)
{
	assert(uart == UART_NUM_1);
	return step(uninstall);
}

int uart_tx_chars(int uart, const char *src, uint32_t len)
{
	struct transfer *p = sim.active;
	assert(uart == UART_NUM_1 && p->writes == p->drains && sim.now - p->start < p->budget);
	assert(len && len == p->len - p->sent && !memcmp(src, sim.frame + p->sent, len));
	if (++p->writes == p->bad_write) return p->bad_count;
	unsigned n = len < p->fifo ? len : p->fifo;
	p->sent += n;
	return (int)n;
}

esp_err_t uart_wait_tx_done(int uart, uint32_t ticks)
{
	struct transfer *p = sim.active;
	assert(uart == UART_NUM_1 && ++p->drains == p->writes);
	assert(ticks && ticks == p->budget - (sim.now - p->start));
	sim.now += p->drain_result == ESP_ERR_TIMEOUT ? ticks : p->drain_ticks;
	return p->drain_result;
}

int uart_read_bytes(int uart, void *dst, uint32_t len, TickType_t wait)
{
	struct transfer *p = sim.active;
	TickType_t elapsed = sim.now - p->start;
	assert(p->sent == p->len && p->writes == p->drains);
	assert(uart == UART_NUM_1 && len == 1 && elapsed < p->budget && wait == p->budget - elapsed);
	if (++p->reads == 2 && p->second_read != 1) return p->second_read;
	sim.now += p->byte_ticks;
	*(uint8_t *)dst = (uint8_t)p->reads;
	return 1;
}

int sec1210_read_imsi(const struct sec1210_io *io, char imsi[16])
{
	step(card);
	memcpy(imsi, "001010123456789", 16);
	sim.active = &sim.request;
	sim.request.start = sim.now;
	uint8_t buf[4] = {0};
	int rc = sim.result;
	if (!rc) rc = io->write(io->ctx, sim.frame, sim.request.len);
	if (!rc) rc = io->read(io->ctx, buf, 3);
	if (!rc) rc = io->read(io->ctx, buf + 3, 1);
	if (!rc) assert(!memcmp(buf, (uint8_t[]){1, 2, 3, 4}, 4));
	assert(sim.request.writes == sim.request.drains && io->begin_cleanup);
	sim.active = &sim.off;
	sim.off.start = sim.now;
	io->begin_cleanup(io->ctx);
	int off = io->write(io->ctx, sim.frame, sim.off.len);
	if (!off) off = io->read(io->ctx, buf, 2);
	return rc ? rc : off;
}

static int capture_line(const char *line)
{
	assert(!sim.line[0] && strlen(line) < sizeof(sim.line));
	strcpy(sim.line, line);
	return 0;
}

static void check(int expected)
{
	assert(probe(sim.tx, sim.rx, sim.rst) == expected);
	assert(sim.next == done && !sim.line[0]);
}

static void test_setup(void)
{
	init();
	const int invalid[][3] = {
		{-1, -1, -1}, {-1, 5, 6}, {4, -1, 6}, {4, 5, -1}, {4, 4, 6}, {4, 5, 4},
		{4, 5, 5}, {22, 5, 6}, {4, 25, 6}, {4, 5, 23}, {49, 5, 6}, {4, 49, 6}, {4, 5, 49},
	};
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
		assert(probe(invalid[i][0], invalid[i][1], invalid[i][2]) == -EINVAL);
	assert(sim.next == install);
	/* A high-numbered reset GPIO needs a 64-bit bit mask. */
	sim.tx = 40;
	sim.rx = 41;
	sim.rst = 48;
	check(0);
	const enum stage errors[] = {install, configure, pins, assert_reset, output, flush,
				     release_reset, hold_reset, uninstall};
	for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
		init();
		sim.fail = errors[i];
		check(-EIO);
	}
	for (int stage = hold_reset; stage <= uninstall; stage++) {
		init();
		sim.result = -EACCES;
		sim.fail = stage;
		check(-EACCES);
	}
}

static void test_io(void)
{
	init();
	sim.off.fifo = 5;
	check(0);
	assert(sim.request.writes == 3 && sim.off.writes == 3);
	/* No progress, UART failure or an invalid byte count after a partial write. */
	const int counts[] = {0, -1, 300};
	for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
		init();
		sim.request.bad_write = 2;
		sim.request.bad_count = counts[i];
		check(-EIO);
		assert(sim.request.writes == 2 && !sim.request.reads && sim.off.reads == 2);
	}
	for (int n = -1; n <= 2; n++) {
		if (n == 1) continue;
		init();
		sim.request.second_read = n;
		check(n ? -EIO : -ETIMEDOUT);
		assert(sim.request.reads == 2);
	}
	init();
	sim.request.drain_ticks = 500;
	check(-ETIMEDOUT);
	assert(sim.request.writes == 1 && !sim.request.reads && sim.off.reads == 2);
	init();
	sim.request.len = 13;
	sim.request.drain_ticks = 500;
	check(-ETIMEDOUT);
	assert(!sim.request.reads && sim.off.reads == 2);
	init();
	sim.request.byte_ticks = 250;
	check(-ETIMEDOUT);
	assert(sim.request.reads == 2 && sim.off.reads == 2);
	/* Two read calls share the deadline. The last byte must arrive before it. */
	for (unsigned at = 499; at <= 500; at++) {
		init();
		sim.request.len = 13;
		sim.request.drain_ticks = at - 40;
		check(at == 499 ? 0 : -ETIMEDOUT);
		assert(sim.request.reads == 4 && sim.off.reads == 2);
	}
}

static void test_cleanup(void)
{
	init();
	sim.off.bad_write = 1;
	check(-EIO);
	assert(!sim.off.reads);
	for (unsigned at = 24; at <= 25; at++) {
		init();
		/* Tick counter wraps during power-off. */
		sim.now -= 40;
		sim.off.drain_ticks = at - 2;
		check(at == 24 ? 0 : -ETIMEDOUT);
		assert(sim.off.reads == 2);
	}
	const esp_err_t errors[] = {ESP_FAIL, ESP_ERR_TIMEOUT};
	for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
		int expected = errors[i] == ESP_FAIL ? -EIO : -ETIMEDOUT;
		init();
		sim.request.drain_result = errors[i];
		check(expected);
		assert(!sim.request.reads && sim.off.reads == 2);
		init();
		sim.off.drain_result = errors[i];
		check(expected);
		assert(!sim.off.reads);
		init();
		sim.off.second_read = errors[i] == ESP_FAIL ? -1 : 0;
		check(expected);
	}
	init();
	sim.result = -EACCES;
	sim.off.drain_result = ESP_ERR_TIMEOUT;
	check(-EACCES);
}

int main(void)
{
	test_setup();
	test_io();
	test_cleanup();
	const struct { int result; const char *line; } messages[] = {
		{0, "USIM identity read OK."},
		{-EINVAL, "Set three distinct GPIOs in menuconfig under Hardware SIM probe."},
		{-EACCES, "USIM access restricted. No PIN attempted."},
		{-ENOENT, "USIM application or identity file unavailable."},
		{-ENODEV, "Card missing or changed."},
		{-ENOTSUP, "Unsupported card or reader mode. A 1.8 V T=0 card is required."},
		{-EBADMSG, "Malformed card or reader response."},
		{-ETIMEDOUT, "Reader timeout."},
		{-EIO, "USIM probe failed."},
	};
	for (size_t i = 0; i < sizeof(messages) / sizeof(messages[0]); i++) {
		init();
		sim.result = messages[i].result;
		app_main();
		assert(sim.next == done && !strcmp(sim.line, messages[i].line));
	}
	puts("ESP USIM probe passed");
}
