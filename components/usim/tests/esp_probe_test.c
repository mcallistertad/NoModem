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
static struct fixture {
	enum stage next, fail;
	TickType_t now, start, write_ticks, byte_ticks;
	int tx, rx, rst, result, written, reads, second_read;
	char line[96];
} sim;

static void init(void)
{
	/* With the two 100ms delays the tick counter wraps during the first read. */
	sim = (struct fixture){.next = install, .now = UINT32_MAX - 21,
			       .tx = CONFIG_USIM_TX_GPIO, .rx = CONFIG_USIM_RX_GPIO, .rst = CONFIG_USIM_RST_GPIO,
			       .byte_ticks = 10, .written = 3, .second_read = 1};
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

int uart_write_bytes(int uart, const void *src, size_t len)
{
	assert(uart == UART_NUM_1 && len == 3 && !memcmp(src, "cmd", 3));
	sim.now += sim.write_ticks;
	return sim.written;
}

int uart_read_bytes(int uart, void *dst, uint32_t len, TickType_t wait)
{
	TickType_t elapsed = sim.now - sim.start;
	assert(uart == UART_NUM_1 && len == 1 && elapsed < 500 && wait == 500 - elapsed);
	if (++sim.reads == 2 && sim.second_read != 1) return sim.second_read;
	sim.now += sim.byte_ticks;
	*(uint8_t *)dst = (uint8_t)sim.reads;
	return 1;
}

int sec1210_read_imsi(const struct sec1210_io *io, char imsi[16])
{
	step(card);
	memcpy(imsi, "001010123456789", 16);
	if (sim.result) return sim.result;
	sim.start = sim.now;
	uint8_t buf[4] = {0};
	int rc = io->write(io->ctx, (const uint8_t *)"cmd", 3);
	if (!rc) rc = io->read(io->ctx, buf, 3);
	if (!rc) rc = io->read(io->ctx, buf + 3, 1);
	if (!rc) assert(!memcmp(buf, (uint8_t[]){1, 2, 3, 4}, 4));
	return rc;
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
	for (int n = -1; n < 3; n++) {
		init();
		sim.written = n;
		check(-EIO);
		assert(!sim.reads);
	}
	for (int n = -1; n <= 0; n++) {
		init();
		sim.second_read = n;
		check(n ? -EIO : -ETIMEDOUT);
		assert(sim.reads == 2);
	}
	init();
	sim.write_ticks = 500;
	check(-ETIMEDOUT);
	assert(!sim.reads);
	init();
	sim.byte_ticks = 250;
	check(-ETIMEDOUT);
	assert(sim.reads == 2);
	/* Two read calls share the deadline. The last byte must arrive before it. */
	for (unsigned at = 499; at <= 500; at++) {
		init();
		sim.write_ticks = at - 40;
		check(at == 499 ? 0 : -ETIMEDOUT);
		assert(sim.reads == 4);
	}
}

int main(void)
{
	test_setup();
	test_io();
	const struct { int result; const char *line; } messages[] = {
		{0, "USIM identity read OK."},
		{-EINVAL, "Set three distinct GPIOs in menuconfig under Hardware SIM probe."},
		{-EACCES, "USIM access restricted. No PIN attempted."},
		{-ENOENT, "USIM application or identity file unavailable."},
		{-ENODEV, "Card missing or changed."},
		{-ENOTSUP, "Unsupported card protocol or reader mode. T=0 required."},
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
