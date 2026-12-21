/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Read-only USIM check on a host with a PC/SC reader. Never print card data. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <PCSC/wintypes.h>
#include <PCSC/winscard.h>
#else
#include <winscard.h>
#endif

#include "usim.h"

struct card {
	SCARDHANDLE handle;
	DWORD protocol;
};

static int transmit(void *ctx, const uint8_t *cmd, size_t cmd_len, uint8_t *reply, size_t *reply_len)
{
	const struct card *card = ctx;
	const SCARD_IO_REQUEST *pci = card->protocol == SCARD_PROTOCOL_T0 ? SCARD_PCI_T0 : SCARD_PCI_T1;
	DWORD n = (DWORD)*reply_len;
	if (n != *reply_len || (DWORD)cmd_len != cmd_len) return -EOVERFLOW;
	LONG rc = SCardTransmit(card->handle, pci, cmd, (DWORD)cmd_len, NULL, reply, &n);
	if (rc != SCARD_S_SUCCESS) return -EIO;
	*reply_len = n;
	return 0;
}

static int fail(const char *message)
{
	fprintf(stderr, "%s\n", message);
	return EXIT_FAILURE;
}

static int list_readers(SCARDCONTEXT context)
{
	DWORD size = 0;
	LONG rc = SCardListReaders(context, NULL, NULL, &size);
	if ((DWORD)rc == SCARD_E_NO_READERS_AVAILABLE || (rc == SCARD_S_SUCCESS && size <= 1))
		return fail("No PC/SC readers found.");
	if (rc != SCARD_S_SUCCESS) return fail("Cannot list PC/SC readers.");

	/* PC/SC returns consecutive NUL-terminated names and an extra NUL. */
	const DWORD capacity = size;
	char *names = malloc(capacity);
	if (!names) return fail("Out of memory.");
	rc = SCardListReaders(context, NULL, names, &size);
	/* Readers can disappear between calls. Use only a complete multi-string
	 * within the byte count reported by the second call. */
	if (rc != SCARD_S_SUCCESS || size > capacity || size < 2 || names[size - 1] || names[size - 2]) {
		free(names);
		return fail("Reader list changed. Try again.");
	}
	for (const char *name = names; *name; name += strlen(name) + 1) puts(name);
	free(names);
	return EXIT_SUCCESS;
}

static int probe(SCARDCONTEXT context, const char *name)
{
	/* Do not interleave file selection with another user's card session. */
	struct card card;
	LONG rc = SCardConnect(context, name, SCARD_SHARE_EXCLUSIVE, SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1,
			       &card.handle, &card.protocol);
	if ((DWORD)rc == SCARD_E_SHARING_VIOLATION) return fail("Reader is busy.");
	if ((DWORD)rc == SCARD_E_NO_SMARTCARD) return fail("No card in the selected reader.");
	if (rc != SCARD_S_SUCCESS) return fail("Cannot connect to the card. Check the reader name with --list.");
	if (card.protocol != SCARD_PROTOCOL_T0 && card.protocol != SCARD_PROTOCOL_T1) {
		SCardDisconnect(card.handle, SCARD_LEAVE_CARD);
		return fail("Unsupported reader protocol.");
	}

	const struct usim_reader reader = {.ctx = &card, .transmit = transmit};
	char imsi[16];
	int result = usim_read_imsi(&reader, imsi);
	for (size_t i = 0; i < sizeof(imsi); i++) ((volatile char *)imsi)[i] = 0;
	if (SCardDisconnect(card.handle, SCARD_LEAVE_CARD) != SCARD_S_SUCCESS && !result)
		return fail("Could not release the card.");
	switch (result) {
	case 0:
		puts("USIM identity read OK.");
		return EXIT_SUCCESS;
	case -EACCES: return fail("USIM access restricted. No PIN attempted.");
	case -ENOENT: return fail("USIM application or identity file unavailable.");
	case -EBADMSG: return fail("Malformed USIM response.");
	default: return fail("USIM read failed.");
	}
}

int main(int argc, char **argv)
{
	int list = argc == 2 && !strcmp(argv[1], "--list");
	if (!list && !(argc == 3 && !strcmp(argv[1], "--reader") && argv[2][0])) {
		int help = argc == 2 && !strcmp(argv[1], "--help");
		fputs("Usage: usim_probe --list | --reader \"PC/SC reader name\" | --help\n", help ? stdout : stderr);
		return help ? EXIT_SUCCESS : EXIT_FAILURE;
	}
	SCARDCONTEXT context;
	if (SCardEstablishContext(SCARD_SCOPE_USER, NULL, NULL, &context) != SCARD_S_SUCCESS)
		return fail("PC/SC service unavailable.");
	int result = list ? list_readers(context) : probe(context, argv[2]);
	SCardReleaseContext(context);
	return result;
}
