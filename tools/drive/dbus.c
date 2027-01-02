/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The session bus: dbus.h says what this is and how much of the protocol it
 * is. The wire format is D-Bus's own and documented -- a message is a header
 * of typed fields and a body of typed arguments -- and what is here is the
 * part a portal needs: a call answered, a signal waited for, and the `a{sv}`
 * of results read back.
 *
 * Little-endian only: the network order is the one no bus on a machine of
 * this tree's speaks, and a peer that did is refused rather than misread.
 */
#include "dbus.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define ENDIAN_LITTLE 'l'
#define MSG_METHOD_CALL 1
#define MSG_METHOD_RETURN 2
#define MSG_ERROR 3
#define MSG_SIGNAL 4

#define FLAG_NO_REPLY 0x1

/* The header's field codes. */
#define FIELD_PATH 1
#define FIELD_INTERFACE 2
#define FIELD_MEMBER 3
#define FIELD_ERROR_NAME 4
#define FIELD_REPLY_SERIAL 5
#define FIELD_DESTINATION 6
#define FIELD_SENDER 7
#define FIELD_SIGNATURE 8

/* The signals a call is answered through, kept while its reply is read: a
 * portal can post its Response before the bus delivers the call's own answer,
 * and one dropped is a call that waits for a signal already come. */
/* ---- a buffer ------------------------------------------------------------ */

void dbuf_put(DBuf *b, const void *p, size_t n)
{
	/* No storage is a buffer to grow whatever its count says: -fanalyzer
	 * does not tie `cap` to `p`. */
	if (!b->p || b->n + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap : 256;
		while (cap < b->n + n + 1)
			cap *= 2;
		char *q = realloc(b->p, cap);
		if (!q) {
			b->lost = true;
			return;
		}
		b->p   = q;
		b->cap = cap;
	}
	memcpy(b->p + b->n, p, n);
	b->n += n;
}

void dbuf_free(DBuf *b)
{
	free(b->p);
	b->p = NULL;
	b->n = b->cap = 0;
	b->lost = false;
}

static void put_u32(DBuf *b, uint32_t v)
{
	const unsigned char c[4] = { (unsigned char)(v & 0xFF),
								 (unsigned char)((v >> 8) & 0xFF),
								 (unsigned char)((v >> 16) & 0xFF),
								 (unsigned char)((v >> 24) & 0xFF) };
	dbuf_put(b, c, 4);
}

static void put_u8(DBuf *b, unsigned char v)
{
	dbuf_put(b, &v, 1);
}

/* D-Bus pads every field to its own alignment, counted from the message's
 * first byte: the header is what the bus reads first. */
static void align_to(DBuf *b, size_t n)
{
	while (b->n % n)
		put_u8(b, 0);
}

static void put_string(DBuf *b, const char *s)
{
	const uint32_t n = (uint32_t)strlen(s);
	put_u32(b, n);
	dbuf_put(b, s, n);
	put_u8(b, 0);
}

static void put_signature_raw(DBuf *b, const char *s)
{
	const size_t n = strlen(s);
	put_u8(b, (unsigned char)n);
	dbuf_put(b, s, n);
	put_u8(b, 0);
}

/* ---- the body's arguments, written --------------------------------------- */

void dbuf_align(DBuf *b, size_t n)
{
	align_to(b, n);
}

void dbuf_str(DBuf *b, const char *s)
{
	align_to(b, 4);
	put_string(b, s);
}

void dbuf_obj(DBuf *b, const char *s)
{
	align_to(b, 4);
	put_string(b, s);
}

void dbuf_i32(DBuf *b, int32_t v)
{
	align_to(b, 4);
	put_u32(b, (uint32_t)v);
}

void dbuf_u32_arg(DBuf *b, uint32_t v)
{
	align_to(b, 4);
	put_u32(b, v);
}

void dbuf_double(DBuf *b, double v)
{
	align_to(b, 8);
	unsigned char c[8];
	uint64_t      bits;
	memcpy(&bits, &v, sizeof bits);
	for (int i = 0; i < 8; i++)
		c[i] = (unsigned char)((bits >> (8 * i)) & 0xFF);
	dbuf_put(b, c, 8);
}

/* The `a{sv}` the portal's options and results are: an array's byte length,
 * then its entries. D-Bus measures that length from the *first element*,
 * not from the length word: the pad between them is the array's own
 * alignment, outside its length. Returns where the length word landed, four
 * bytes, which dbuf_dict_close() fills in -- the caller must not assume the
 * offset it saw before the call, since the open aligns first. */
size_t dbuf_dict_open(DBuf *b)
{
	align_to(b, 4);
	const size_t at = b->n;
	put_u32(b, 0);
	/* The pad to the first element's eight follows the length even when
	 * there are no elements: it is the array's own alignment, and a body
	 * that ends with an empty `a{sv}` (OpenPipeWireRemote's) is short
	 * without it, which the bus refuses. */
	align_to(b, 8);
	return at;
}

void dbuf_dict_entry(DBuf *b, const char *key, char type, const void *v)
{
	align_to(b, 8);
	put_string(b, key);
	const char sig[2] = { type, 0 };
	put_signature_raw(b, sig);
	switch (type) {
	case 's':
	case 'o':
		align_to(b, 4);
		put_string(b, (const char *)v);
		break;
	case 'u':
		align_to(b, 4);
		put_u32(b, *(const uint32_t *)v);
		break;
	case 'i':
		align_to(b, 4);
		put_u32(b, (uint32_t)*(const int32_t *)v);
		break;
	case 'b':
		align_to(b, 4);
		put_u32(b, *(const int *)v ? 1u : 0u);
		break;
	default:
		break;
	}
}

/* The length goes at the first four bytes of the array: the caller opened the
 * dictionary at `dict_at`, four-byte aligned, and the entries began at the
 * next eight. */
/* The length goes at the length word the caller opened at `dict_at`, and is
 * the distance to the end from the *first element's* eight-alignment: the
 * pad between the word and that alignment is not the array's bytes. The
 * dictionary writer keeps the first element eight-aligned, so the length is
 * from `elems_at`, which the open's alignment put just past the word. */
void dbuf_dict_close(DBuf *b, size_t dict_at)
{
	const size_t elems_at = (dict_at + 4 + 7u) & ~(size_t)7u;
	const uint32_t len = b->n > elems_at ? (uint32_t)(b->n - elems_at) : 0u;
	memcpy(b->p + dict_at, &len, sizeof len);
}

/* ---- the connection ------------------------------------------------------ */

/* A monotonic now: a reply's deadline is measured in seconds, and a bus's
 * clock is not this program's if the desktop's is set. */
double dbus_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static bool write_all(int fd, const char *p, size_t n)
{
	while (n) {
		const ssize_t w = write(fd, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		p += w;
		n -= (size_t)w;
	}
	return true;
}

/* The bus at $DBUS_SESSION_BUS_ADDRESS, or NULL: `unix:path=<p>` is what a
 * session of this tree's is, and the only transport here. */
static int bus_connect(char *path_out, size_t n)
{
	const char *addr = getenv("DBUS_SESSION_BUS_ADDRESS");
	if (!addr || !*addr)
		return -1;
	const char *at = strstr(addr, "unix:path=");
	if (!at)
		return -1;
	at += strlen("unix:path=");
	const char *end = strchr(at, ',');
	const size_t len = end ? (size_t)(end - at) : strlen(at);
	if (len >= n)
		return -1;
	memcpy(path_out, at, len);
	path_out[len] = '\0';

	const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	/* This process's alone: a portal's session ends with its connection,
	 * which a recorder started from here would hold open past us. */
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (len >= sizeof sa.sun_path) {
		close(fd);
		return -1;
	}
	memcpy(sa.sun_path, path_out, len + 1);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

/* The peer authentication a session bus takes: EXTERNAL with the uid in hex,
 * then BEGIN. One line each way, NUL-terminated, ending in a newline. */
static bool bus_auth(int fd)
{
	/* EXTERNAL carries the identity hex-encoded: the uid's own digits, not
	 * the number -- `1000` goes as `31303030`. */
	char uid[32];
	snprintf(uid, sizeof uid, "%u", (unsigned)geteuid());
	char hex[80];
	size_t h = 0;
	for (const char *p = uid; *p && h + 2 < sizeof hex; p++)
		h += (size_t)snprintf(hex + h, sizeof hex - h, "%02x", (unsigned)*p);

	/* The protocol opens with a nul byte, then the command: a client that
	 * writes the line alone has its connection reset. */
	const char nul = 0;
	char       line[128];
	const int  n = snprintf(line, sizeof line, "AUTH EXTERNAL %s\r\n", hex);
	if (n <= 0 || (size_t)n >= sizeof line || !write_all(fd, &nul, 1) ||
		!write_all(fd, line, (size_t)n))
		return false;
	char reply[256];
	size_t got = 0;
	while (got < sizeof reply - 1) {
		const ssize_t r = read(fd, reply + got, 1);
		if (r <= 0)
			return false;
		got += (size_t)r;
		if (got >= 2 && reply[got - 2] == '\r' && reply[got - 1] == '\n')
			break;
	}
	reply[got] = '\0';
	if (strncmp(reply, "OK ", 3) != 0)
		return false;
	/* Unix descriptors are only delivered to a client that negotiated them:
	 * NEGOTIATE_UNIX_FD after the grant, and the bus's AGREE_UNIX_FD. Without
	 * it a portal's OpenPipeWireRemote returns NotSupported -- the bus cannot
	 * hand the descriptor on -- which is not the portal refusing. */
	const char negotiate[] = "NEGOTIATE_UNIX_FD\r\n";
	if (!write_all(fd, negotiate, sizeof negotiate - 1))
		return false;
	char agreed[64];
	size_t ag = 0;
	while (ag < sizeof agreed - 1) {
		const ssize_t r = read(fd, agreed + ag, 1);
		if (r <= 0)
			return false;
		ag += (size_t)r;
		if (ag >= 2 && agreed[ag - 2] == '\r' && agreed[ag - 1] == '\n')
			break;
	}
	agreed[ag] = '\0';
	/* A bus that does not take the negotiation (ERROR) is still usable for
	 * every call but a descriptor's; the round's input needs none. */
	const char begin[] = "BEGIN\r\n";
	return write_all(fd, begin, sizeof begin - 1);
}

/* A message's descriptors, taken into the bus or closed where it has room
 * for no more: a descriptor nobody will take is never left open. */
static void got_fds_add(Dbus *b, const struct cmsghdr *c)
{
	if (c->cmsg_len < CMSG_LEN(0))
		return;
	const size_t n =
		(c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
	const unsigned char *data =
		(const unsigned char *)CMSG_DATA((struct cmsghdr *)c);
	for (size_t k = 0; k < n; k++) {
		int one;
		memcpy(&one, data + k * sizeof one, sizeof one);
		if (b->nfds < (int)(sizeof b->got_fds / sizeof b->got_fds[0]))
			b->got_fds[b->nfds++] = one;
		else
			close(one);
	}
}

bool dbus_read_message(Dbus *b, DBuf *out, DMsg *m)
{
	unsigned char head[16];
	size_t        got = 0;
	for (int k = 0; k < b->nfds; k++)
		if (b->got_fds[k] >= 0)
			close(b->got_fds[k]);
	b->nfds = 0;
	while (got < sizeof head) {
		/* The bus attaches a message's descriptors (SCM_RIGHTS) to the
		 * first bytes of it, so the header's own read is where they come;
		 * a portal's OpenPipeWireRemote answers with one. */
		struct msghdr mh;
		struct iovec  iov;
		char          cbuf[CMSG_SPACE(sizeof(int) * 8)];
		memset(&mh, 0, sizeof mh);
		iov.iov_base     = head + got;
		iov.iov_len      = sizeof head - got;
		mh.msg_iov       = &iov;
		mh.msg_iovlen    = 1;
		mh.msg_control   = cbuf;
		mh.msg_controllen = sizeof cbuf;
		const ssize_t r = recvmsg(b->fd, &mh, 0);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return false;
		}
		for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c;
			 c = CMSG_NXTHDR(&mh, c))
			if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
				got_fds_add(b, c);
		got += (size_t)r;
	}
	if (head[0] != ENDIAN_LITTLE)
		return false; /* the other order is not on any bus here */
	const uint32_t body_len = (uint32_t)head[4] | (uint32_t)head[5] << 8 |
							  (uint32_t)head[6] << 16 |
							  (uint32_t)head[7] << 24;
	const uint32_t fields_len = (uint32_t)head[12] | (uint32_t)head[13] << 8 |
								(uint32_t)head[14] << 16 |
								(uint32_t)head[15] << 24;
	const size_t pad  = (8 - (16 + fields_len) % 8) % 8;
	/* The bus reads exactly the header, the pad to the body, and the body;
	 * nothing follows. */
	const size_t rest = fields_len + pad + body_len;
	/* A message longer than this program is willing to hold is a bus or a
	 * handset saying something that is not one of these calls. */
	if (rest > 16u * 1024u * 1024u)
		return false;
	out->n    = 0;
	out->lost = false;
	dbuf_put(out, head, sizeof head);
	char *tail = malloc(rest ? rest : 1);
	if (!tail)
		return false;
	size_t have = 0;
	while (have < rest) {
		/* recvmsg, not read: the descriptors a message carries can be
		 * attached to a later byte than the header's, and a plain read
		 * would leave them in the socket's control queue. */
		struct msghdr mh;
		struct iovec  iov;
		char          cbuf[CMSG_SPACE(sizeof(int) * 8)];
		memset(&mh, 0, sizeof mh);
		iov.iov_base      = tail + have;
		iov.iov_len       = rest - have;
		mh.msg_iov        = &iov;
		mh.msg_iovlen     = 1;
		mh.msg_control    = cbuf;
		mh.msg_controllen = sizeof cbuf;
		const ssize_t r   = recvmsg(b->fd, &mh, 0);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			free(tail);
			return false;
		}
		for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c;
			 c = CMSG_NXTHDR(&mh, c))
			if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
				got_fds_add(b, c);
		have += (size_t)r;
	}
	dbuf_put(out, tail, rest);
	free(tail);
	/* Read whole off the socket but not held: dropped, never parsed short. */
	if (out->lost)
		return false;

	memset(m, 0, sizeof *m);
	m->type   = head[1];
	m->raw    = (unsigned char *)out->p;
	m->raw_n  = out->n;
	m->serial = (uint32_t)head[8] | (uint32_t)head[9] << 8 |
				(uint32_t)head[10] << 16 | (uint32_t)head[11] << 24;

	/* The fields: a byte's code, a signature, then a value at its type's
	 * alignment. Every alignment is the value's own, from the message's
	 * first byte and not from the field's. */
	const char *base = (const char *)out->p;
	size_t      at   = 16;
	const size_t fields_end = 16 + fields_len;
	while (at + 2 < fields_end) {
		/* An array of struct: each field's struct is eight-aligned, and
		 * the padding between them is noughts. A nought there is the pad
		 * the last field left, which the array's length reaches. */
		at = (at + 7u) & ~(size_t)7u;
		if (at + 2 >= fields_end)
			break;
		if (at + 2 > out->n || fields_end > out->n)
			break;
		const unsigned char code = (unsigned char)base[at];
		if (code == 0) {
			at++;
			continue;
		}
		const unsigned char slen = (unsigned char)base[at + 1];
		at += 2;
		if (at + slen + 1 > fields_end)
			break;
		const char type = slen ? base[at] : 'u';
		at += (size_t)slen + 1;
		if (type == 'g') {
			if (at >= fields_end)
				break;
			const size_t slen2 = (unsigned char)base[at];
			if (slen2 >= fields_end - at - 1)
				break;
			const char *val2 = base + at + 1;
			if (val2[slen2])
				break;
			if (code == FIELD_SIGNATURE)
				m->sig = val2;
			at += slen2 + 2;
			continue;
		}
		at = (at + 3u) & ~(size_t)3u;
		if (at + 4 > fields_end)
			break;
		if (type == 's' || type == 'o') {
			const uint32_t len = (uint32_t)(unsigned char)base[at] |
								 (uint32_t)(unsigned char)base[at + 1] << 8 |
								 (uint32_t)(unsigned char)base[at + 2] << 16 |
								 (uint32_t)(unsigned char)base[at + 3] << 24;
			if (len >= fields_end - at - 4)
				break;
			const char *val = base + at + 4;
			if (val[len])
				break;
			switch (code) {
			case FIELD_PATH: m->path = val; break;
			case FIELD_INTERFACE: m->iface = val; break;
			case FIELD_MEMBER: m->member = val; break;
			case FIELD_ERROR_NAME: m->error = val; break;
			case FIELD_DESTINATION: m->dest = val; break;
			case FIELD_SENDER: m->sender = val; break;
			default: break;
			}
			at += 4u + len + 1u;
		} else if (type == 'u') {
			const uint32_t v = (uint32_t)(unsigned char)base[at] |
							   (uint32_t)(unsigned char)base[at + 1] << 8 |
							   (uint32_t)(unsigned char)base[at + 2] << 16 |
							   (uint32_t)(unsigned char)base[at + 3] << 24;
			if (code == FIELD_REPLY_SERIAL)
				m->reply_serial = v;
			at += 4;
		} else {
			break;
		}
	}
	m->body_at = 16 + fields_len + pad;
	return true;
}

Dbus *dbus_open(void)
{
	char path[256];
	const int fd = bus_connect(path, sizeof path);
	if (fd < 0)
		return NULL;
	if (!bus_auth(fd)) {
		close(fd);
		return NULL;
	}
	Dbus *b = calloc(1, sizeof *b);
	if (!b) {
		close(fd);
		return NULL;
	}
	/* A bus that stops talking is a failed call, not a hung tool, and a
	 * portal's consent dialog is the one wait that is a person's: the
	 * socket waits out five minutes of it. */
	struct timeval tv = { 300, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	b->fd = fd;
	/* Every connection says Hello first: the bus refuses everything else
	 * with `:not.active.yet`. Its answer's first argument is our unique
	 * name, which a portal's Request path is built from. */
	if (!dbus_call(b, "org.freedesktop.DBus", "/org/freedesktop/DBus",
				   "org.freedesktop.DBus", "Hello", "")) {
		close(fd);
		b->fd = -1;
		free(b);
		return NULL;
	}
	char name[128];
	if (dbus_reply_string(b, name, sizeof name))
		snprintf(b->unique, sizeof b->unique, "%s", name);
	return b;
}

void dbus_close(Dbus *b)
{
	if (!b)
		return;
	for (int i = 0; i < b->nfds; i++)
		if (b->got_fds[i] >= 0)
			close(b->got_fds[i]);
	if (b->fd >= 0)
		close(b->fd);
	dbus_msg_free(&b->last);
	free(b);
}

/* The descriptor the last message carried, taken out of the bus's care:
 * the caller closes it. -1 where there was none. */
int dbus_take_fd(Dbus *b)
{
	if (!b || b->nfds <= 0)
		return -1;
	const int fd = b->got_fds[0];
	memmove(b->got_fds, b->got_fds + 1, sizeof b->got_fds[0] * 7);
	b->nfds--;
	return fd;
}

void dbus_msg_free(DMsg *m)
{
	if (!m)
		return;
	free(m->raw);
	memset(m, 0, sizeof *m);
}

/* ---- a method call ------------------------------------------------------- */

static bool header_write(DBuf *out, unsigned char type, unsigned char flags,
						 uint32_t serial, const char *path,
						 const char *iface, const char *member,
						 const char *dest, const char *sig)
{
	put_u8(out, ENDIAN_LITTLE);
	put_u8(out, type);
	put_u8(out, flags);
	put_u8(out, 1);  /* protocol version */
	put_u32(out, 0); /* body length: the caller fills it in */
	put_u32(out, serial);

	/* The field array: its length, padding to the first element's eight,
	 * then the elements. The length is the elements' alone, without that
	 * padding, and the body begins eight-aligned after them. */
	const size_t len_at = out->n;
	put_u32(out, 0);
	align_to(out, 8);
	const size_t elems_at = out->n;

	if (path) {
		align_to(out, 8);
		put_u8(out, FIELD_PATH);
		put_signature_raw(out, "o");
		align_to(out, 4);
		put_string(out, path);
	}
	if (iface) {
		align_to(out, 8);
		put_u8(out, FIELD_INTERFACE);
		put_signature_raw(out, "s");
		align_to(out, 4);
		put_string(out, iface);
	}
	if (member) {
		align_to(out, 8);
		put_u8(out, FIELD_MEMBER);
		put_signature_raw(out, "s");
		align_to(out, 4);
		put_string(out, member);
	}
	if (dest) {
		align_to(out, 8);
		put_u8(out, FIELD_DESTINATION);
		put_signature_raw(out, "s");
		align_to(out, 4);
		put_string(out, dest);
	}
	if (sig && *sig) {
		/* The field's type is `g`, the signature of a signature, and the
		 * body's signature is that field's value. */
		align_to(out, 8);
		put_u8(out, FIELD_SIGNATURE);
		put_signature_raw(out, "g");
		put_signature_raw(out, sig);
	}
	/* dbuf_put() drops what it has no memory for, so the length's own four
	 * bytes, or any field after them, may never have been written. */
	if (out->lost || out->n < len_at + sizeof(uint32_t))
		return false;
	/* The field array's length is the bytes from its first element to the
	 * last field's value's end -- the padding up to the body's eight is not
	 * in it, and the body begins at the next eight after the array. */
	const uint32_t fields = (uint32_t)(out->n - elems_at);
	memcpy(out->p + len_at, &fields, sizeof fields);
	return true;
}

/* The bytes of one call, body included, into `h`. False where the buffer
 * had no memory: a header whose length field was never written is a message
 * the bus refuses. */
static bool call_bytes(DBuf *h, unsigned char flags, uint32_t serial,
					   const char *dest, const char *path,
					   const char *iface, const char *member,
					   const char *sig, const DBuf *body)
{
	/* dbuf_put() stops quietly when it has no memory, so a header it cut
	 * short is caught here and not sent. */
	if (!header_write(h, MSG_METHOD_CALL, flags, serial, path, iface, member,
					  dest, sig))
		return false;
	/* The body begins at its own eight, whatever its length. Its byte
	 * length is the body's own; the bus reads exactly the header, the pad to
	 * the body, and the body -- nothing after it. */
	align_to(h, 8);
	if (body && body->lost)
		return false;
	if (body && body->n) {
		const uint32_t len = (uint32_t)body->n;
		memcpy(h->p + 4, &len, sizeof len);
		dbuf_put(h, body->p, body->n);
	}
	return !h->lost;
}

bool dbus_call_with(Dbus *b, const char *dest, const char *path,
					const char *iface, const char *member, const char *sig,
					const DBuf *body)
{
	if (!b || b->fd < 0)
		return false;
	const uint32_t serial = ++b->serial;
	DBuf           h      = { 0 };
	if (!call_bytes(&h, 0, serial, dest, path, iface, member, sig, body)) {
		dbuf_free(&h);
		return false;
	}
	const bool sent = write_all(b->fd, h.p, h.n);
	dbuf_free(&h);
	if (!sent)
		return false;
	DMsg got = { 0 };
	if (!dbus_reply(b, serial, &got, 10.0)) {
		dbus_msg_free(&got);
		return false;
	}
	/* Kept either way, for dbus_error_name(): the caller may say what the
	 * bus or the service refused. And an error is false, as dbus.h says:
	 * answered true, a refused NotifyKeyboardKeycode was a key sent. */
	dbus_msg_free(&b->last);
	b->last = got;
	b->has  = true;
	return got.type != MSG_ERROR;
}

bool dbus_call(Dbus *b, const char *dest, const char *path, const char *iface,
			   const char *member, const char *sig)
{
	return dbus_call_with(b, dest, path, iface, member, sig, NULL);
}

bool dbus_call_write(Dbus *b, const char *dest, const char *path,
					 const char *iface, const char *member, const char *sig,
					 const DBuf *body)
{
	if (!b || b->fd < 0)
		return false;
	const uint32_t serial = ++b->serial;
	DBuf           h      = { 0 };
	const bool ok = call_bytes(&h, FLAG_NO_REPLY, serial, dest, path, iface,
							   member, sig, body);
	if (ok && !write_all(b->fd, h.p, h.n)) {
		dbuf_free(&h);
		return false;
	}
	dbuf_free(&h);
	return ok;
}

bool dbus_call_write_expect(Dbus *b, const char *dest, const char *path,
							const char *iface, const char *member,
							const char *sig, const DBuf *body)
{
	if (!b || b->fd < 0)
		return false;
	const uint32_t serial = ++b->serial;
	DBuf           h      = { 0 };
	const bool ok = call_bytes(&h, 0, serial, dest, path, iface, member,
							   sig, body);
	if (ok && !write_all(b->fd, h.p, h.n)) {
		dbuf_free(&h);
		return false;
	}
	dbuf_free(&h);
	return ok;
}

uint32_t dbus_last_serial(const Dbus *b)
{
	return b ? b->serial : 0;
}

bool dbus_unique_name(const Dbus *b, char *out, size_t n)
{
	if (!b || !b->unique[0])
		return false;
	snprintf(out, n, "%s", b->unique);
	return true;
}

bool dbus_add_match(Dbus *b, const char *rule)
{
	if (!b || b->fd < 0)
		return false;
	const uint32_t serial = ++b->serial;
	DBuf           body   = { 0 };
	dbuf_str(&body, rule);
	DBuf h = { 0 };
	bool ok = false;
	if (call_bytes(&h, FLAG_NO_REPLY, serial, "org.freedesktop.DBus",
				   "/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch",
				   "s", &body))
		ok = write_all(b->fd, h.p, h.n);
	dbuf_free(&body);
	dbuf_free(&h);
	return ok;
}

/* ---- reading messages ---------------------------------------------------- */

bool dbus_next(Dbus *b, DMsg *out, double timeout_s)
{
	if (!b || b->fd < 0)
		return false;
	struct pollfd pfd = { b->fd, POLLIN, 0 };
	const int pr = poll(&pfd, 1, (int)(timeout_s * 1000.0));
	if (pr <= 0)
		return false;
	DBuf raw = { 0 };
	if (!dbus_read_message(b, &raw, out)) {
		dbuf_free(&raw);
		return false;
	}
	return true;
}

bool dbus_reply(Dbus *b, uint32_t serial, DMsg *out, double timeout_s)
{
	const double end = dbus_now() + timeout_s;
	for (;;) {
		const double left = end - dbus_now();
		if (left <= 0.0)
			return false;
		DMsg m;
		memset(&m, 0, sizeof m);
		if (!dbus_next(b, &m, left))
			return false;
		if ((m.type == MSG_METHOD_RETURN || m.type == MSG_ERROR) &&
			m.reply_serial == serial) {
			*out = m;
			return true;
		}
		/* A signal (NameAcquired, NameLost, a portal's Response read while
		 * a synchronous call is answered) or another call's answer: not
		 * this one's, and dropped. A caller that waits for a Response
		 * reads `dbus_next()` itself, so none is owed a queue. */
		dbus_msg_free(&m);
	}
}

/* ---- a body read back ---------------------------------------------------- */

void dcur_body(DCur *c, const DMsg *m)
{
	c->base = m->raw;
	c->p    = m->raw + m->body_at;
	c->end  = m->raw + m->raw_n;
}

bool dcur_align(DCur *c, size_t n)
{
	const size_t off  = (size_t)(c->p - c->base);
	const size_t skip = (n - off % n) % n;
	if ((size_t)(c->end - c->p) < skip)
		return false;
	c->p += skip;
	return true;
}

bool dcur_u32(DCur *c, uint32_t *v)
{
	if (!dcur_align(c, 4) || c->end - c->p < 4)
		return false;
	*v = (uint32_t)c->p[0] | (uint32_t)c->p[1] << 8 | (uint32_t)c->p[2] << 16 |
		 (uint32_t)c->p[3] << 24;
	c->p += 4;
	return true;
}

bool dcur_i32(DCur *c, int32_t *v)
{
	uint32_t u;
	if (!dcur_u32(c, &u))
		return false;
	*v = (int32_t)u;
	return true;
}

bool dcur_double(DCur *c, double *v)
{
	if (!dcur_align(c, 8) || c->end - c->p < 8)
		return false;
	uint64_t bits = 0;
	for (int i = 0; i < 8; i++)
		bits |= (uint64_t)c->p[i] << (8 * i);
	c->p += 8;
	memcpy(v, &bits, sizeof *v);
	return true;
}

bool dcur_str(DCur *c, char *out, size_t n)
{
	uint32_t len;
	if (!dcur_u32(c, &len))
		return false;
	if ((size_t)(c->end - c->p) < (size_t)len + 1 || (size_t)len >= n)
		return false;
	memcpy(out, c->p, len);
	out[len] = '\0';
	c->p += (size_t)len + 1;
	return true;
}

bool dcur_obj(DCur *c, char *out, size_t n)
{
	return dcur_str(c, out, n);
}

bool dcur_sig(DCur *c, char *out, size_t n)
{
	if (c->end - c->p < 1)
		return false;
	const size_t len = (size_t)*c->p++;
	if ((size_t)(c->end - c->p) < len + 1 || len >= n)
		return false;
	memcpy(out, c->p, len);
	out[len] = '\0';
	c->p += len + 1;
	return true;
}

/* A variant: its signature, then its value where that type's alignment puts
 * it. `val` is left on the value, for the reader of that type; `c` is left
 * after the value only where the type's length is known here -- the value
 * readers move `val`, and c is moved by the caller's dcur_skip_value(). */
bool dcur_variant(DCur *c, char *sig, size_t sig_n, DCur *val)
{
	if (!dcur_sig(c, sig, sig_n) || !sig[0])
		return false;
	size_t al = 1;
	switch (sig[0]) {
	case 'u':
	case 'i':
	case 'b':
	case 'h':
	case 's':
	case 'o':
	case 'a':
		al = 4;
		break;
	case 'x':
	case 't':
	case 'd':
	case '(':
	case '{':
		al = 8;
		break;
	default:
		al = 1;
		break;
	}
	if (!dcur_align(c, al))
		return false;
	*val = *c;
	return true;
}

/* A dictionary or array: its byte length, then a sub-cursor over it. */
bool dcur_array(DCur *c, DCur *sub)
{
	uint32_t len;
	if (!dcur_u32(c, &len))
		return false;
	/* The elements begin at the array's own alignment -- eight for a
	 * struct or a dict, four for a string -- and the length counts from
	 * there, not from the length word. */
	if (!dcur_align(c, 8))
		return false;
	if ((size_t)(c->end - c->p) < len)
		return false;
	sub->base = c->base;
	sub->p    = c->p;
	sub->end  = c->p + len;
	c->p += len;
	return true;
}

/* One `a{sv}` entry: eight-aligned, a key, then a variant. The entry's
 * variant is handed to the caller, which reads it and then asks for the
 * next: `d` walks the dictionary, and this does not move `c`. */
bool dcur_dict_entry(DCur *d, char *key, size_t kn, char *sig, size_t sn,
					 DCur *val)
{
	if (!dcur_align(d, 8) || !dcur_str(d, key, kn))
		return false;
	return dcur_variant(d, sig, sn, val);
}

/* The alignment of the type `c` begins. */
static size_t type_align(char c)
{
	switch (c) {
	case 'n': case 'q':
		return 2;
	case 'i': case 'u': case 'b': case 'h': case 's': case 'o': case 'a':
		return 4;
	case 'x': case 't': case 'd': case '(': case '{':
		return 8;
	default:
		return 1;
	}
}

/* The end of the one complete type at `sig`, or NULL where there is none. */
static const char *type_end(const char *sig, int depth)
{
	if (depth > 32 || !*sig)
		return NULL;
	if (*sig == 'a')
		return type_end(sig + 1, depth + 1);
	if (*sig == '(' || *sig == '{') {
		const char shut = *sig == '(' ? ')' : '}';
		for (sig++; *sig != shut;)
			if (!(sig = type_end(sig, depth + 1)))
				return NULL;
		return sig + 1;
	}
	return strchr("ybnqiuxtdhsogv", *sig) ? sig + 1 : NULL;
}

static bool skip_type(DCur *c, const char *sig, int depth)
{
	if (depth > 32)
		return false;
	size_t fixed = 0;
	switch (sig[0]) {
	case 'y':
		fixed = 1;
		break;
	case 'n': case 'q':
		fixed = 2;
		break;
	case 'i': case 'u': case 'b': case 'h':
		fixed = 4;
		break;
	case 'x': case 't': case 'd':
		fixed = 8;
		break;
	case 's': case 'o': {
		uint32_t len;
		if (!dcur_u32(c, &len) || (size_t)(c->end - c->p) < (size_t)len + 1)
			return false;
		c->p += (size_t)len + 1;
		return true;
	}
	case 'g': {
		if (c->p == c->end)
			return false;
		const size_t len = (size_t)*c->p++;
		if ((size_t)(c->end - c->p) < len + 1)
			return false;
		c->p += len + 1;
		return true;
	}
	case 'v': {
		char in[256];
		if (!dcur_sig(c, in, sizeof in))
			return false;
		const char *e = type_end(in, 0);
		return e && !*e && skip_type(c, in, depth + 1);
	}
	case 'a': {
		/* The length counts from the first element, which is at its own
		 * alignment, an empty array's too. */
		uint32_t len;
		if (!type_end(sig, 0) || !dcur_u32(c, &len) ||
			!dcur_align(c, type_align(sig[1])) ||
			(size_t)(c->end - c->p) < len)
			return false;
		c->p += len;
		return true;
	}
	case '(': case '{': {
		const char *e = type_end(sig, 0);
		if (!e || !dcur_align(c, 8))
			return false;
		for (const char *m = sig + 1; m < e - 1; m = type_end(m, 0))
			if (!skip_type(c, m, depth + 1))
				return false;
		return true;
	}
	default:
		return false;
	}
	if (!dcur_align(c, fixed) || (size_t)(c->end - c->p) < fixed)
		return false;
	c->p += fixed;
	return true;
}

/* A value of any type: `c` past it, for a dictionary's walk where nobody
 * asked for it. */
bool dcur_skip_value(DCur *c, const char *sig)
{
	const char *e = type_end(sig, 0);
	return e && !*e && skip_type(c, sig, 0);
}

/* A string's bytes at `p`, which D-Bus writes as a length, the bytes and a
 * nul. */
static bool string_at(const char *p, size_t left, char *out, size_t n)
{
	if (left < 5)
		return false;
	const uint32_t len = (uint32_t)(unsigned char)p[0] |
						 (uint32_t)(unsigned char)p[1] << 8 |
						 (uint32_t)(unsigned char)p[2] << 16 |
						 (uint32_t)(unsigned char)p[3] << 24;
	if ((size_t)len + 5 > left || (size_t)len >= n)
		return false;
	memcpy(out, p + 4, len);
	out[len] = '\0';
	return true;
}

/* A `a{sv}`'s `key`, as a string or object path, or as an unsigned. The
 * cursor walks the whole dictionary and is left past it. */
static bool dict_find(DCur *c, const char *key, char *out, size_t n,
					  uint32_t *num, bool want_num)
{
	DCur d;
	if (!dcur_array(c, &d))
		return false;
	for (;;) {
		char k[128], sig[256];
		DCur v;
		if (d.p == d.end)
			return false;
		if (!dcur_dict_entry(&d, k, sizeof k, sig, sizeof sig, &v))
			return false;
		if (!strcmp(k, key)) {
			if (want_num && sig[0] == 'u')
				return dcur_u32(&v, num);
			if (!want_num && (sig[0] == 's' || sig[0] == 'o'))
				return dcur_str(&v, out, n);
		}
		if (!dcur_skip_value(&v, sig))
			return false;
		d = v;
	}
}

bool dcur_dict_find_str(DCur *c, const char *key, char *out, size_t n)
{
	return dict_find(c, key, out, n, NULL, false);
}

bool dcur_dict_find_u32(DCur *c, const char *key, uint32_t *v)
{
	return dict_find(c, key, NULL, 0, v, true);
}

bool dbus_error_name(Dbus *b, char *out, size_t n)
{
	if (!b || !b->has || !b->last.raw || !b->last.error)
		return false;
	snprintf(out, n, "%s", b->last.error);
	return true;
}

bool dbus_reply_string(Dbus *b, char *out, size_t n)
{
	if (!b || !b->has || !b->last.raw || b->last.body_at >= b->last.raw_n)
		return false;
	return string_at((const char *)b->last.raw + b->last.body_at,
					 b->last.raw_n - b->last.body_at, out, n);
}
