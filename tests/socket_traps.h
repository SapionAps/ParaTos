#pragma once
#include <mint/mintbind.h>
#include <mint/osbind.h>
#include <stdint.h>
#include "../tos_errors.h"

/* Raw m68k programs deliberately spell out the trap payloads independently
 * of the bridge and pt/libc's BSD wrappers. */
static int test_socket_traps(void)
{
	static struct {
		uint16_t family;
		char path[128];
	} address = { 1, "C:\\GSOCK.TMP" }, received = {0};
	struct {
		void *base;
		int32_t length;
	} iov;
	static struct {
		void *name;
		int32_t namelen;
		void *vectors;
		int32_t count;
		void *rights;
		int32_t rightslen;
		int32_t flags;
	} message = {0};
	int16_t pair[2], sent, got;
	int32_t size = sizeof(received);
	int32_t limit = 4096;
	long server, client, connection, fd;
	char data = 'h';

	(void)Fdelete(address.path);
	server = Fsocket(1, 1, 0);
	client = Fsocket(1, 1, 0);
	if (server < 0 || client < 0) return 1;
	if (Fbind(server, &address, sizeof(address)) || Flisten(server, 2) ||
		Fcntl(client, 0x100, 4) || Fconnect(client, &address, sizeof(address)) != -325L) return 2;
	connection = Faccept(server, 0, 0);
	if (connection < 0 || Fgetpeername(client, &received, &size) ||
		received.family != 1) return 3;
	for (unsigned i = 0; i < sizeof("C:\\GSOCK.TMP"); i++)
		if (received.path[i] != address.path[i]) return 3;
	if (Fsetsockopt(client, 0xffffL, 7, &limit, sizeof(limit))) return 4;
	size = sizeof(limit);
	limit = 0;
	if (Fgetsockopt(client, 0xffffL, 7, &limit, &size) || limit != 4096) return 5;
	if (Fsendto(client, &data, 1, 0, 0, 0) != 1) return 6;
	data = 0;
	size = sizeof(received);
	if (Frecvfrom(connection, &data, 1, 0, &received, &size) != 1 || data != 'h' || size != 0)
		return 7;
	if (Fshutdown(client, 1) || Fread(connection, 1, &data) != 0 ||
		Fclose(client) || Fclose(connection) || Fclose(server) || Fdelete(address.path))
		return 8;

	if (Fsocketpair(1, 5, 0, pair)) return 9;
	(void)Fdelete("C:\\GRIGHTS.TMP");
	fd = Fcreate("C:\\GRIGHTS.TMP", 0);
	if (fd < 0 || Fwrite(fd, 1, "G") != 1 || Fseek(0, fd, 0) != 0) return 10;
	sent = fd;
	iov.base = &data;
	iov.length = 1;
	message.vectors = &iov;
	message.count = 1;
	/* GEMDOS rejects an oversized packet before touching its payload. The
	 * bridge must preserve that result for both forms of the send call. */
	iov.length = INT32_MAX;
	if (Fsendto(pair[0], &data, iov.length, 0, 0, 0) != TOS_EMSGSIZE ||
		Fsendmsg(pair[0], &message, 0) != TOS_EMSGSIZE) return 14;
	iov.length = 1;
	message.rights = &sent;
	message.rightslen = 2;
	if (Fsendmsg(pair[0], &message, 0x10000000L) != 1 || Fclose(sent)) return 11;
	message.rights = &got;
	if (Frecvmsg(pair[1], &message, 0x70000000L) != 1 ||
		message.rightslen != 2 || message.flags != 8 || got < 0) return 12;
	if ((Fcntl(got, 0, 1) & 1) != 1 || Fread(got, 1, &data) != 1 || data != 'G' || Fclose(got) ||
		Fclose(pair[0]) || Fclose(pair[1]) || Fdelete("C:\\GRIGHTS.TMP"))
		return 13;

	return 0;
}
