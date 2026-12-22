/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* One local identity check at boot. Never log the card's data. */
#include <errno.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "sec1210.h"

struct deadline {
	TickType_t start, budget;
};

static TickType_t remaining(const struct deadline *d)
{
	TickType_t elapsed = xTaskGetTickCount() - d->start;
	return elapsed < d->budget ? d->budget - elapsed : 0;
}

static void begin_cleanup(void *ctx)
{
	/* Leave time to send power-off and read its reply even after a timeout. */
	struct deadline *d = ctx;
	d->start = xTaskGetTickCount();
	d->budget = pdMS_TO_TICKS(250);
}

static int send_bytes(void *ctx, const uint8_t *src, size_t len)
{
	/* No TX ring buffer. Fill the available FIFO, then wait for the wire to
	 * go idle so even the last power-off byte leaves before reset. */
	while (len) {
		if (!remaining(ctx)) return -ETIMEDOUT;
		int n = uart_tx_chars(UART_NUM_1, (const char *)src, (uint32_t)len);
		esp_err_t rc = uart_wait_tx_done(UART_NUM_1, remaining(ctx));
		if (n <= 0 || (size_t)n > len) return -EIO;
		if (rc != ESP_OK) return rc == ESP_ERR_TIMEOUT ? -ETIMEDOUT : -EIO;
		src += n;
		len -= n;
	}
	return remaining(ctx) ? 0 : -ETIMEDOUT;
}

static int read_bytes(void *ctx, uint8_t *dst, size_t len)
{
	while (len) {
		TickType_t wait = remaining(ctx);
		if (!wait) return -ETIMEDOUT;
		/* The driver can restart its timeout on each partial receive. */
		int n = uart_read_bytes(UART_NUM_1, dst, 1, wait);
		if (!n) return -ETIMEDOUT;
		if (n != 1) return -EIO;
		dst++;
		len--;
	}
	/* The final byte may be delivered at or after the deadline. */
	return remaining(ctx) ? 0 : -ETIMEDOUT;
}

static int probe(int tx, int rx, int rst)
{
#if CONFIG_ESP_CONSOLE_UART && CONFIG_ESP_CONSOLE_UART_NUM == 1
#error "The USIM reader needs UART1. Choose UART0 or USB for the console."
#endif
	if (tx < 0 || rx < 0 || rst < 0 || tx == rx || tx == rst || rx == rst ||
	    !GPIO_IS_VALID_OUTPUT_GPIO(tx) || !GPIO_IS_VALID_GPIO(rx) || !GPIO_IS_VALID_OUTPUT_GPIO(rst))
		return -EINVAL;
	const gpio_config_t reset = {.pin_bit_mask = 1ULL << rst, .mode = GPIO_MODE_OUTPUT};
	const uart_config_t cfg = {
		.baud_rate = 115200, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
		.stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
	};
	if (uart_driver_install(UART_NUM_1, 1024, 0, 0, NULL, 0) != ESP_OK) return -EIO;
	int rc = -EIO;
	if (uart_param_config(UART_NUM_1, &cfg) != ESP_OK ||
	    uart_set_pin(UART_NUM_1, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK ||
	    gpio_set_level(rst, 1) != ESP_OK || gpio_config(&reset) != ESP_OK) goto done;
	vTaskDelay(pdMS_TO_TICKS(100));
	if (uart_flush_input(UART_NUM_1) != ESP_OK) goto done;
	if (gpio_set_level(rst, 0) != ESP_OK) goto hold;
	vTaskDelay(pdMS_TO_TICKS(100));

	struct deadline timer = {.start = xTaskGetTickCount(), .budget = pdMS_TO_TICKS(5000)};
	const struct sec1210_io io = {
		.ctx = &timer, .write = send_bytes, .read = read_bytes, .begin_cleanup = begin_cleanup,
	};
	char imsi[16];
	rc = sec1210_read_imsi(&io, imsi);
	for (size_t i = 0; i < sizeof(imsi); i++) ((volatile char *)imsi)[i] = 0;
hold:
	/* Try both cleanup steps while preserving any earlier card error. */
	if (gpio_set_level(rst, 1) != ESP_OK && !rc) rc = -EIO;
done:
	if (uart_driver_delete(UART_NUM_1) != ESP_OK && !rc) rc = -EIO;
	return rc;
}

void app_main(void)
{
	switch (probe(CONFIG_USIM_TX_GPIO, CONFIG_USIM_RX_GPIO, CONFIG_USIM_RST_GPIO)) {
	case 0: puts("USIM identity read OK."); break;
	case -EINVAL: puts("Set three distinct GPIOs in menuconfig under Hardware SIM probe."); break;
	case -EACCES: puts("USIM access restricted. No PIN attempted."); break;
	case -ENOENT: puts("USIM application or identity file unavailable."); break;
	case -ENODEV: puts("Card missing or changed."); break;
	case -ENOTSUP: puts("Unsupported card or reader mode. A 1.8 V T=0 card is required."); break;
	case -EBADMSG: puts("Malformed card or reader response."); break;
	case -ETIMEDOUT: puts("Reader timeout."); break;
	default: puts("USIM probe failed."); break;
	}
}
