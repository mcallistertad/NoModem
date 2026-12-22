/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef NOMODEM_SEC1210_H_
#define NOMODEM_SEC1210_H_

#include <stddef.h>
#include <stdint.h>

/* UART callbacks must transfer exactly len bytes within a bounded time.
 * Return 0 on success or a negative errno. No local echo. */
struct sec1210_io {
	void *ctx;
	int (*write)(void *ctx, const uint8_t *src, size_t len);
	int (*read)(void *ctx, uint8_t *dst, size_t len);
	/* Optional. Start a separate bounded I/O budget for the power-off attempt,
	 * even if the operation exhausted its own deadline. */
	void (*begin_cleanup)(void *ctx);
};

/* Single-slot SEC1210-URT, 1.8 V, active T=0 only. Start with a freshly reset
 * reader. Always attempt card deactivation. See usim_read_imsi for output. */
int sec1210_read_imsi(const struct sec1210_io *io, char imsi[16]);

#endif
