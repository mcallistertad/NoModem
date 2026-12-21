/* SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "esp_err.h"

/* ESP32-S3 numbering skips GPIO22 through GPIO25. */
#define GPIO_IS_VALID_GPIO(n) (((n) >= 0 && (n) <= 21) || ((n) >= 26 && (n) <= 48))
#define GPIO_IS_VALID_OUTPUT_GPIO(n) GPIO_IS_VALID_GPIO(n)
enum { GPIO_MODE_OUTPUT = 2 };
typedef struct {
	uint64_t pin_bit_mask;
	int mode;
} gpio_config_t;
int gpio_config(const gpio_config_t *cfg);
int gpio_set_level(int pin, uint32_t level);
