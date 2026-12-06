/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The session bus, as much of it as a window server's portal needs: the
 * connection, the authentication a peer connection makes, a method call
 * matched to its answer, the signals a portalled call is answered through
 * (`org.freedesktop.portal.Request`), and the body's arguments read back.
 *
 * A tool's client, not the library's: the library opens no bus and links
 * nothing for one.
 */
#ifndef FNL_DRIVE_DBUS_H
#define FNL_DRIVE_DBUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A growable byte buffer, for a message's header and body. */
typedef struct {
	char  *p;
	size_t n, cap;
	/* A put found no memory and dropped its bytes: whatever was built
	 * since is short, and is never sent. Cleared by dbuf_free(). */
	bool   lost;
} DBuf;

/* One message, whole. Its strings point into `raw`, which D-Bus terminates
 * with the nul it writes beside every length, so each is a C string. */
typedef struct {
	unsigned char  type; /* 1 call, 2 return, 3 error, 4 signal */
	uint32_t       serial, reply_serial;
	const char    *path, *iface, *member, *dest, *sender, *error, *sig;
	size_t         body_at; /* raw + body_at is the first argument */
	unsigned char *raw;
	size_t         raw_n;
} DMsg;

typedef struct {
	int    fd;
	DMsg   last; /* the answer a call is matched to */
	bool   has;  /* whether `last` holds a message */
	uint32_t serial;
	char   unique[128]; /* this connection's name, which Hello answered */
	/* The descriptors carried by the last message read: a portal's
	 * OpenPipeWireRemote hands one back as SCM_RIGHTS, and it is not in the
	 * body the cursor walks. Taken by the caller, else closed. */
	int    got_fds[8];
	int    nfds;
} Dbus;

/* Monotonic seconds: what a reply's deadline is measured in. */
double dbus_now(void);

void dbuf_put(DBuf *b, const void *p, size_t n);
void dbuf_free(DBuf *b);

/* The bus at $DBUS_SESSION_BUS_ADDRESS, authenticated and greeted, or NULL. */
Dbus *dbus_open(void);
void  dbus_close(Dbus *b);

/* One method call, answered or refused: false where the answer was an
 * error, whose name is then `dbus_error_name()`. `sig` is the body's
 * signature, empty for a call with no arguments. */
bool dbus_call(Dbus *b, const char *dest, const char *path, const char *iface,
			   const char *member, const char *sig);

/* The same, with a body the caller has built: the arguments' alignment is
 * D-Bus's, and these writers keep it. */
bool dbus_call_with(Dbus *b, const char *dest, const char *path,
					const char *iface, const char *member,
					const char *sig, const DBuf *body);

/* One method call written and not waited for: the answer is somebody else's
 * (a portal's Request answers with a signal). */
bool dbus_call_write(Dbus *b, const char *dest, const char *path,
					 const char *iface, const char *member, const char *sig,
					 const DBuf *body);

/* The same, with the call's own answer expected as well: a portal emits the
 * Response of a call it takes -- sometimes before the method's return is
 * flushed -- and answers a call it will not take with an error and no
 * Response at all. The caller reads `dbus_next()` for either. */
bool dbus_call_write_expect(Dbus *b, const char *dest, const char *path,
							const char *iface, const char *member,
							const char *sig, const DBuf *body);

/* The serial the last call was sent with: what `dbus_reply()` is asked for
 * where a call is written and its answer read apart -- a portal call, whose
 * answer is a Response signal and not this call's return. */
uint32_t dbus_last_serial(const Dbus *b);

/* This connection's own name, `:1.N`, which the bus gave it in Hello's
 * answer: a portal's Request path is built from it. */
bool dbus_unique_name(const Dbus *b, char *out, size_t n);

/* Whether the bus delivers the signals a rule matches. */
bool dbus_add_match(Dbus *b, const char *rule);

/* The next message of any kind. False on a timeout or a closed bus. */
bool dbus_next(Dbus *b, DMsg *out, double timeout_s);

/* The answer carrying `serial` as its reply. False on a timeout or a closed
 * bus. */
bool dbus_reply(Dbus *b, uint32_t serial, DMsg *out, double timeout_s);

void dbus_msg_free(DMsg *m);

/* The descriptor the last message carried (a portal's OpenPipeWireRemote),
 * taken out of the bus's care: the caller closes it. -1 where there was
 * none. */
int dbus_take_fd(Dbus *b);

/* The body's arguments, as far as this tree's calls go: a string, an object
 * path, an integer, a double, and an `a{sv}`. */
void dbuf_align(DBuf *b, size_t n);
void dbuf_str(DBuf *b, const char *s);
void dbuf_obj(DBuf *b, const char *s);
void dbuf_i32(DBuf *b, int32_t v);
void dbuf_u32_arg(DBuf *b, uint32_t v);
void dbuf_double(DBuf *b, double v);
/* `a{sv}`: remember `b->n` before dbuf_dict_open(), and hand it to the
 * close, which writes the array's length there. */
size_t dbuf_dict_open(DBuf *b);
void dbuf_dict_entry(DBuf *b, const char *key, char type, const void *v);
void dbuf_dict_close(DBuf *b, size_t dict_at);

/* ---- a body read back ---------------------------------------------------- */

/* A cursor over one message, or over an array inside it. Alignments count
 * from the message's first byte, which is why a sub-cursor keeps `base`. */
typedef struct {
	const unsigned char *base, *p, *end;
} DCur;

void dcur_body(DCur *c, const DMsg *m);
bool dcur_align(DCur *c, size_t n);
bool dcur_u32(DCur *c, uint32_t *v);
bool dcur_i32(DCur *c, int32_t *v);
bool dcur_double(DCur *c, double *v);
bool dcur_str(DCur *c, char *out, size_t n);
bool dcur_obj(DCur *c, char *out, size_t n);
bool dcur_sig(DCur *c, char *out, size_t n);
/* A variant: its signature, then `val` left on the value, aligned. */
bool dcur_variant(DCur *c, char *sig, size_t sig_n, DCur *val);
/* An array's byte length, then `sub` over it and `c` past it. */
bool dcur_array(DCur *c, DCur *sub);
/* One `a{sv}` entry of `d`: its key, its variant's signature, and `val` on
 * the value (`d` is left there for the next entry). */
bool dcur_dict_entry(DCur *d, char *key, size_t kn, char *sig, size_t sn,
					 DCur *val);
/* Past a variant's value, from `val`: what `dcur_dict_entry()` needs for a
 * type nobody asked for. */
bool dcur_skip_value(DCur *c, const char *sig);

/* The `key` of the `a{sv}` at `c`, as a string or object path, or as an
 * unsigned. The cursor is left past the dictionary. */
bool dcur_dict_find_str(DCur *c, const char *key, char *out, size_t n);
bool dcur_dict_find_u32(DCur *c, const char *key, uint32_t *v);

/* The first string (or object path) argument of the last reply. */
bool dbus_reply_string(Dbus *b, char *out, size_t n);

/* The last reply's first boolean, for a call that answers yes or no. */
bool dbus_reply_bool(Dbus *b, bool *v);

/* The error name of the last reply, where it was one. */
bool dbus_error_name(Dbus *b, char *out, size_t n);

/* One whole message off the bus: the bytes into `out`, parsed into `m`,
 * which points into them. */
bool dbus_read_message(Dbus *b, DBuf *out, DMsg *m);

#endif /* FNL_DRIVE_DBUS_H */
