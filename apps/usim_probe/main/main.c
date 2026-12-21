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

static int send_bytes(void *ctx, const uint8_t *src, size_t len)
{
	(void)ctx;
	return uart_write_bytes(UART_NUM_1, src, len) == (int)len ? 0 : -EIO;
}

static int read_bytes(void *ctx, uint8_t *dst, size_t len)
{
	/* One budget for the whole probe, including time extensions. */
	const TickType_t start = *(const TickType_t *)ctx;
	const TickType_t budget = pdMS_TO_TICKS(5000);
	while (len) {
		TickType_t elapsed = xTaskGetTickCount() - start;
		if (elapsed >= budget) return -ETIMEDOUT;
		/* The driver can restart its timeout on each partial receive. */
		int n = uart_read_bytes(UART_NUM_1, dst, 1, budget - elapsed);
		if (n < 0) return -EIO;
		if (!n) return -ETIMEDOUT;
		dst += n;
		len -= n;
	}
	/* The final byte may be delivered at or after the deadline. */
	return xTaskGetTickCount() - start < budget ? 0 : -ETIMEDOUT;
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

	TickType_t start = xTaskGetTickCount();
	const struct sec1210_io io = {.ctx = &start, .write = send_bytes, .read = read_bytes};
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
	case -ENOTSUP: puts("Unsupported card protocol or reader mode. T=0 required."); break;
	case -EBADMSG: puts("Malformed card or reader response."); break;
	case -ETIMEDOUT: puts("Reader timeout."); break;
	default: puts("USIM probe failed."); break;
	}
}
