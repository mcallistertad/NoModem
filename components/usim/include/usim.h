/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef NOMODEM_USIM_H_
#define NOMODEM_USIM_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A powered card with exclusive access to its basic channel. Exchange one short
 * APDU, returning 0 or a negative errno. *reply_len is the buffer capacity on
 * entry and the actual byte count (including SW1 and SW2) on success. */
struct usim_reader {
	void *ctx;
	int (*transmit)(void *ctx, const uint8_t *cmd, size_t cmd_len,
			uint8_t *reply, size_t *reply_len);
};

/* Select the first USIM in EF.DIR and read EF.IMSI. Blocking, no PIN attempts.
 * Returns 0 and a NUL-terminated identity, or a negative errno and a cleared
 * output. Do not log the identity. Wipe it after use. */
int usim_read_imsi(const struct usim_reader *reader, char imsi[16]);

#ifdef __cplusplus
}
#endif
#endif
