/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From components/usim: cc -std=c11 -Iinclude -Itests/fakes tests/pcsc_test.c usim.c -o pcsc_test */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <winscard.h>

enum scenario {
	usage, no_service, readers, no_readers, empty, list_error, no_memory, list_changed, grown,
	shrunk, unterminated, truncated_list, busy, absent, connect_error,
	unsupported, io_error, locked, missing, malformed, disconnect_error, locked_disconnect_error, t0, t1,
};
static enum scenario mode;
static int have_context, connected, exchanges;

static LONG SCardEstablishContext(DWORD scope, const void *a, const void *b, SCARDCONTEXT *context)
{
	assert(mode != usage && !have_context && scope == SCARD_SCOPE_USER && !a && !b);
	if (mode == no_service) return -1;
	have_context = 1;
	*context = 42;
	return SCARD_S_SUCCESS;
}

static LONG SCardReleaseContext(SCARDCONTEXT context)
{
	assert(context == 42 && have_context && !connected);
	have_context = 0;
	return SCARD_S_SUCCESS;
}

static LONG SCardListReaders(SCARDCONTEXT context, const char *groups, char *out, DWORD *size)
{
	static const char names[] = "Reader A\0Reader B\0";
	assert(context == 42 && have_context && !groups && mode >= readers && mode <= truncated_list);
	if (mode == no_readers) return (LONG)SCARD_E_NO_READERS_AVAILABLE;
	if (!out) {
		if (mode == list_error) return -1;
		*size = mode == empty ? 1 : sizeof(names);
		return SCARD_S_SUCCESS;
	}
	if (mode == list_changed) return -1;
	assert(*size >= sizeof(names));
	memcpy(out, names, sizeof(names));
	/* Only the first name and its terminator count. No final empty entry. */
	*size = mode == truncated_list ? sizeof("Reader A") : sizeof(names);
	if (mode == grown) (*size)++;
	if (mode == shrunk) *size = 0;
	if (mode == unterminated) out[*size - 1] = 'A';
	return SCARD_S_SUCCESS;
}

static LONG SCardConnect(SCARDCONTEXT context, const char *name, DWORD share, DWORD protocols,
			 SCARDHANDLE *handle, DWORD *active)
{
	assert(context == 42 && have_context && !connected && mode >= busy);
	assert(!strcmp(name, "Reader B") && share == SCARD_SHARE_EXCLUSIVE);
	assert(protocols == (SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1));
	if (mode == busy) return (LONG)SCARD_E_SHARING_VIOLATION;
	if (mode == absent) return (LONG)SCARD_E_NO_SMARTCARD;
	if (mode == connect_error) return -1;
	*active = mode == unsupported ? 4 : mode == t1 ? SCARD_PROTOCOL_T1 : SCARD_PROTOCOL_T0;
	*handle = 17;
	connected = 1;
	return SCARD_S_SUCCESS;
}

static LONG SCardDisconnect(SCARDHANDLE handle, DWORD disposition)
{
	assert(connected && handle == 17 && disposition == SCARD_LEAVE_CARD);
	connected = 0;
	return mode == disconnect_error || mode == locked_disconnect_error ? -1 : SCARD_S_SUCCESS;
}

static LONG SCardTransmit(SCARDHANDLE handle, const SCARD_IO_REQUEST *pci, const uint8_t *cmd,
			  DWORD len, SCARD_IO_REQUEST *recv_pci, uint8_t *reply, DWORD *size)
{
	static const uint8_t ok[] = {0x90, 0};
	static const uint8_t dir[] = {0x61, 9, 0x4f, 7, 0xa0, 0, 0, 0, 0x87, 0x10, 2, 0x90, 0};
	static const uint8_t identity[] = {8, 9, 0x10, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0x90, 0};
	static const uint8_t denied[] = {0x69, 0x82};
	static const uint8_t not_found[] = {0x6a, 0x82};
	assert(connected && handle == 17 && !recv_pci && len >= 5);
	exchanges++;
	if (mode == io_error || mode == unsupported) return -1;
	assert(pci->dwProtocol == (mode == t1 ? SCARD_PROTOCOL_T1 : SCARD_PROTOCOL_T0));
	assert(cmd[1] == 0xa4 || cmd[1] == 0xb2 || cmd[1] == 0xb0);
	const uint8_t *data = ok;
	size_t n = sizeof(ok);
	if (cmd[1] == 0xb2) {
		data = mode == missing ? not_found : dir;
		n = mode == missing ? sizeof(not_found) : sizeof(dir);
	} else if (cmd[1] == 0xb0) {
		data = mode == locked || mode == locked_disconnect_error ? denied : identity;
		n = data == denied ? sizeof(denied) : mode == malformed ? 1 : sizeof(identity);
	}
	assert(*size >= n);
	memcpy(reply, data, n);
	*size = (DWORD)n;
	return SCARD_S_SUCCESS;
}

static void *reader_malloc(size_t size)
{
	return mode == no_memory ? NULL : malloc(size);
}

#define malloc reader_malloc
#define main probe_main
#include "../../../scripts/usim_probe.c"
#undef main
#undef malloc

static void check(enum scenario test, char *option, char *name, int status, int count, const char *message)
{
	mode = test;
	exchanges = 0;
	char *argv[] = {"usim_probe", option, name, NULL};
	/* Capture both streams, including diagnostics on late failures. */
	FILE *log = tmpfile();
	int out = dup(STDOUT_FILENO), err = dup(STDERR_FILENO);
	assert(log && out >= 0 && err >= 0 && !fflush(NULL));
	assert(dup2(fileno(log), STDOUT_FILENO) >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
	int rc = probe_main(name ? 3 : option ? 2 : 1, argv);
	assert(!fflush(NULL));
	assert(dup2(out, STDOUT_FILENO) >= 0 && dup2(err, STDERR_FILENO) >= 0);
	close(out);
	close(err);
	rewind(log);
	char text[512] = {0};
	size_t n = fread(text, 1, sizeof(text), log);
	fclose(log);
	assert(n > 0 && n < sizeof(text) && !strstr(text, "001010123456789"));
	assert(rc == status && !have_context && !connected && exchanges == count);
	if (message) assert(strstr(text, message));
	if (test >= list_changed && test <= truncated_list) assert(!strstr(text, "Reader A"));
	if (test == t0 || test == t1) assert(!strcmp(text, "USIM identity read OK.\n"));
	if (status == EXIT_FAILURE) assert(!strstr(text, "OK"));
}

int main(void)
{
	check(usage, "--help", NULL, EXIT_SUCCESS, 0, "Usage");
	check(usage, NULL, NULL, EXIT_FAILURE, 0, "Usage");
	check(usage, "--reader", "", EXIT_FAILURE, 0, "Usage");
	check(usage, "--unknown", NULL, EXIT_FAILURE, 0, "Usage");
	check(usage, "--list", "Reader B", EXIT_FAILURE, 0, "Usage");
	check(no_service, "--list", NULL, EXIT_FAILURE, 0, "service");
	check(readers, "--list", NULL, EXIT_SUCCESS, 0, "Reader A\nReader B\n");
	check(no_readers, "--list", NULL, EXIT_FAILURE, 0, "No PC/SC readers");
	check(empty, "--list", NULL, EXIT_FAILURE, 0, "No PC/SC readers");
	check(list_error, "--list", NULL, EXIT_FAILURE, 0, "Cannot list");
	check(no_memory, "--list", NULL, EXIT_FAILURE, 0, "Out of memory");
	for (int test = list_changed; test <= truncated_list; test++)
		check(test, "--list", NULL, EXIT_FAILURE, 0, "Reader list changed");
	check(busy, "--reader", "Reader B", EXIT_FAILURE, 0, "busy");
	check(absent, "--reader", "Reader B", EXIT_FAILURE, 0, "No card");
	check(connect_error, "--reader", "Reader B", EXIT_FAILURE, 0, "Cannot connect");
	check(unsupported, "--reader", "Reader B", EXIT_FAILURE, 0, NULL);
	check(io_error, "--reader", "Reader B", EXIT_FAILURE, 1, "failed");
	check(locked, "--reader", "Reader B", EXIT_FAILURE, 6, "No PIN attempted");
	check(locked_disconnect_error, "--reader", "Reader B", EXIT_FAILURE, 6, "No PIN attempted");
	check(missing, "--reader", "Reader B", EXIT_FAILURE, 3, "unavailable");
	check(malformed, "--reader", "Reader B", EXIT_FAILURE, 6, "Malformed");
	check(disconnect_error, "--reader", "Reader B", EXIT_FAILURE, 6, NULL);
	check(t0, "--reader", "Reader B", EXIT_SUCCESS, 6, NULL);
	check(t1, "--reader", "Reader B", EXIT_SUCCESS, 6, NULL);
#if SIZE_MAX > UINT32_MAX
	/* No exchange if the caller's byte counts would truncate to PC/SC DWORD. */
	struct card card = {.protocol = SCARD_PROTOCOL_T0};
	size_t n = SIZE_MAX;
	assert(transmit(&card, NULL, 5, NULL, &n) == -EOVERFLOW);
	n = 2;
	assert(transmit(&card, NULL, SIZE_MAX, NULL, &n) == -EOVERFLOW);
#endif
	puts("PC/SC probe passed");
}
