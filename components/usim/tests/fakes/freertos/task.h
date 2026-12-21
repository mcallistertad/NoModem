/* SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include "freertos/FreeRTOS.h"

TickType_t xTaskGetTickCount(void);
void vTaskDelay(TickType_t ticks);
