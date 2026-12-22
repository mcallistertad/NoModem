/* SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

enum {
	UART_PIN_NO_CHANGE = -1, UART_NUM_1 = 1, UART_DATA_8_BITS, UART_PARITY_DISABLE,
	UART_STOP_BITS_1, UART_HW_FLOWCTRL_DISABLE, UART_SCLK_DEFAULT,
};
typedef struct {
	int baud_rate, data_bits, parity, stop_bits, flow_ctrl, source_clk;
} uart_config_t;
int uart_driver_install(int uart, int rx, int tx, int queue_size, void *queue, int flags);
int uart_param_config(int uart, const uart_config_t *cfg);
int uart_set_pin(int uart, int tx, int rx, int rts, int cts);
int uart_flush_input(int uart);
int uart_tx_chars(int uart, const char *src, uint32_t len);
esp_err_t uart_wait_tx_done(int uart, uint32_t ticks);
int uart_read_bytes(int uart, void *dst, uint32_t len, TickType_t wait);
int uart_driver_delete(int uart);
