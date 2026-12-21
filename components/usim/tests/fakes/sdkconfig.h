/* SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once

#define CONFIG_ESP_CONSOLE_UART 1
#ifndef CONFIG_ESP_CONSOLE_UART_NUM
#define CONFIG_ESP_CONSOLE_UART_NUM 0
#endif
#define CONFIG_USIM_TX_GPIO 4
#define CONFIG_USIM_RX_GPIO 5
#define CONFIG_USIM_RST_GPIO 6
