#include "ssh.h"

#include <stdio.h>
#include <string.h>

#include "monocypher.h"
#include "monocypher-ed25519.h"
#include "b64.h"
#include "sha256.h"

#define VERSION_LINE "SSH-2.0-Chaperone_0.1"

enum {
	MSG_DISCONNECT = 1, MSG_IGNORE = 2, MSG_UNIMPLEMENTED = 3, MSG_DEBUG = 4,
	MSG_SERVICE_REQUEST = 5, MSG_SERVICE_ACCEPT = 6,
	MSG_KEXINIT = 20, MSG_NEWKEYS = 21,
	MSG_KEX_ECDH_INIT = 30, MSG_KEX_ECDH_REPLY = 31,
	MSG_USERAUTH_REQUEST = 50, MSG_USERAUTH_FAILURE = 51, MSG_USERAUTH_SUCCESS = 52,
	MSG_USERAUTH_BANNER = 53,
	MSG_GLOBAL_REQUEST = 80, MSG_REQUEST_FAILURE = 82,
	MSG_CHANNEL_OPEN = 90, MSG_CHANNEL_OPEN_CONFIRMATION = 91, MSG_CHANNEL_OPEN_FAILURE = 92,
	MSG_CHANNEL_WINDOW_ADJUST = 93, MSG_CHANNEL_DATA = 94, MSG_CHANNEL_EXTENDED_DATA = 95,
	MSG_CHANNEL_EOF = 96, MSG_CHANNEL_CLOSE = 97, MSG_CHANNEL_REQUEST = 98,
	MSG_CHANNEL_SUCCESS = 99, MSG_CHANNEL_FAILURE = 100,
};

#define MAX_PACKET      35000            // the most RFC 4253 says a server sends
#define CHAN_MAX_PACKET 32768            // what we tell the server to send at most
#define CHAN_WINDOW     (128 * 1024)     // receive window we keep topped up

// ---------------------------------------------------------------- helpers

static int fail(ssh_client *s, const char *why)
{
	if (s->state != SSH_FAILED) {
		snprintf(s->error, sizeof s->error, "%s", why);
		s->state = SSH_FAILED;
	}
	return -1;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void seq_nonce(uint8_t nonce[8], uint32_t seq)
{
	memset(nonce, 0, 4);
	put32(nonce + 4, seq);
}

// Building payloads
typedef struct { uint8_t *p; size_t cap, len; bool over; } writer;

static void w_bytes(writer *w, const void *d, size_t n)
{
	if (w->over || w->len + n > w->cap) { w->over = true; return; }
	memcpy(w->p + w->len, d, n);
	w->len += n;
}
static void w_u8(writer *w, uint8_t v) { w_bytes(w, &v, 1); }
static void w_u32(writer *w, uint32_t v) { uint8_t b[4]; put32(b, v); w_bytes(w, b, 4); }
static void w_string(writer *w, const void *d, size_t n) { w_u32(w, (uint32_t)n); w_bytes(w, d, n); }
static void w_cstr(writer *w, const char *s) { w_string(w, s, strlen(s)); }

// Reading payloads
typedef struct { const uint8_t *p; size_t len; bool bad; } reader;

static uint8_t r_u8(reader *r)
{
	if (r->bad || r->len < 1) { r->bad = true; return 0; }
	uint8_t v = r->p[0]; r->p++; r->len--;
	return v;
}
static uint32_t r_u32(reader *r)
{
	if (r->bad || r->len < 4) { r->bad = true; return 0; }
	uint32_t v = get32(r->p); r->p += 4; r->len -= 4;
	return v;
}
static const uint8_t *r_string(reader *r, size_t *n)
{
	uint32_t len = r_u32(r);
	if (r->bad || r->len < len) { r->bad = true; *n = 0; return NULL; }
	const uint8_t *v = r->p; r->p += len; r->len -= len; *n = len;
	return v;
}
static bool r_skip(reader *r, size_t n)
{
	if (r->bad || r->len < n) { r->bad = true; return false; }
	r->p += n; r->len -= n;
	return true;
}

static bool str_is(const uint8_t *s, size_t n, const char *want)
{
	return s && n == strlen(want) && memcmp(s, want, n) == 0;
}

// Is name one of the comma-separated names in list?
static bool list_has(const uint8_t *list, size_t n, const char *name)
{
	size_t want = strlen(name), start = 0;
	for (size_t i = 0; i <= n; i++) {
		if (i == n || list[i] == ',') {
			if (i - start == want && memcmp(list + start, name, want) == 0) return true;
			start = i + 1;
		}
	}
	return false;
}

// ---------------------------------------------------------------- packets

static int send_packet(ssh_client *s, const uint8_t *payload, size_t plen)
{
	// Unencrypted, the whole packet must be a multiple of 8. With
	// chacha20-poly1305 the length field is left out of that sum.
	size_t base = s->enc_out ? 1 + plen : 5 + plen;
	size_t pad = 8 - base % 8;
	if (pad < 4) pad += 8;
	size_t packet_len = 1 + plen + pad;
	size_t total = 4 + packet_len + (s->enc_out ? 16 : 0);
	if (s->out_len + total > sizeof s->out) return fail(s, "send buffer full");

	uint8_t *p = s->out + s->out_len;
	put32(p, (uint32_t)packet_len);
	p[4] = (uint8_t)pad;
	memcpy(p + 5, payload, plen);
	s->cfg.random(s->cfg.random_ctx, p + 5 + plen, pad);

	if (s->enc_out) {
		uint8_t nonce[8], poly_key[32] = {0};
		seq_nonce(nonce, s->seq_out);
		crypto_chacha20_djb(p, p, 4, s->key_c2s + 32, nonce, 0);
		crypto_chacha20_djb(p + 4, p + 4, packet_len, s->key_c2s, nonce, 1);
		crypto_chacha20_djb(poly_key, poly_key, 32, s->key_c2s, nonce, 0);
		crypto_poly1305(p + 4 + packet_len, p, 4 + packet_len, poly_key);
		crypto_wipe(poly_key, sizeof poly_key);
	}
	s->out_len += total;
	s->seq_out++;
	return 0;
}

// Takes the next whole packet off the input. Returns 1 with the payload,
// 0 when more bytes are needed, -1 on failure. *used is how many input
// bytes to drop once the payload has been handled.
static int next_packet(ssh_client *s, uint8_t **payload, size_t *plen, size_t *used)
{
	if (s->in_len < 4) return 0;
	uint32_t len;
	if (!s->enc_in) {
		len = get32(s->in);
		if (len < 5 || len > MAX_PACKET || (4 + len) % 8 != 0) return fail(s, "bad packet length");
		if (s->in_len < 4 + (size_t)len) return 0;
		*used = 4 + len;
	} else {
		uint8_t nonce[8], lenbuf[4];
		seq_nonce(nonce, s->seq_in);
		crypto_chacha20_djb(lenbuf, s->in, 4, s->key_s2c + 32, nonce, 0);
		len = get32(lenbuf);
		if (len < 8 || len > MAX_PACKET || len % 8 != 0) return fail(s, "bad packet length");
		if (s->in_len < 4 + (size_t)len + 16) return 0;

		uint8_t poly_key[32] = {0}, tag[16];
		crypto_chacha20_djb(poly_key, poly_key, 32, s->key_s2c, nonce, 0);
		crypto_poly1305(tag, s->in, 4 + len, poly_key);
		crypto_wipe(poly_key, sizeof poly_key);
		if (crypto_verify16(tag, s->in + 4 + len) != 0) return fail(s, "packet failed its integrity check");
		crypto_chacha20_djb(s->in + 4, s->in + 4, len, s->key_s2c, nonce, 1);
		*used = 4 + len + 16;
	}
	uint8_t pad = s->in[4];
	if (pad < 4 || (size_t)pad + 1 > len) return fail(s, "bad padding");
	*payload = s->in + 5;
	*plen = len - 1 - pad;
	if (*plen == 0) return fail(s, "empty packet");
	s->seq_in++;
	return 1;
}

// ---------------------------------------------------------------- key exchange

static int send_kexinit(ssh_client *s)
{
	writer w = { s->i_c, sizeof s->i_c, 0, false };
	uint8_t cookie[16];
	s->cfg.random(s->cfg.random_ctx, cookie, sizeof cookie);
	w_u8(&w, MSG_KEXINIT);
	w_bytes(&w, cookie, sizeof cookie);
	w_cstr(&w, "curve25519-sha256,kex-strict-c-v00@openssh.com");
	w_cstr(&w, "ssh-ed25519");
	w_cstr(&w, "chacha20-poly1305@openssh.com");
	w_cstr(&w, "chacha20-poly1305@openssh.com");
	w_cstr(&w, "hmac-sha2-256");  // unused with an AEAD cipher, but the list can't be empty
	w_cstr(&w, "hmac-sha2-256");
	w_cstr(&w, "none");
	w_cstr(&w, "none");
	w_cstr(&w, "");
	w_cstr(&w, "");
	w_u8(&w, 0);    // no guessed packet follows
	w_u32(&w, 0);
	if (w.over) return fail(s, "KEXINIT too big");
	s->i_c_len = w.len;
	return send_packet(s, s->i_c, s->i_c_len);
}

static int on_kexinit(ssh_client *s, const uint8_t *payload, size_t plen)
{
	if (plen > sizeof s->i_s) return fail(s, "server KEXINIT too big");
	memcpy(s->i_s, payload, plen);
	s->i_s_len = plen;

	reader r = { payload + 1, plen - 1, false };
	r_skip(&r, 16);
	size_t n[10];
	const uint8_t *list[10];
	for (int i = 0; i < 10; i++) list[i] = r_string(&r, &n[i]);
	if (r.bad) return fail(s, "bad server KEXINIT");
	if (!list_has(list[0], n[0], "curve25519-sha256")) return fail(s, "server lacks curve25519-sha256");
	if (!list_has(list[0], n[0], "kex-strict-s-v00@openssh.com")) return fail(s, "server lacks strict key exchange (OpenSSH 9.6+ needed)");
	if (!list_has(list[1], n[1], "ssh-ed25519")) return fail(s, "server lacks an ssh-ed25519 host key");
	if (!list_has(list[2], n[2], "chacha20-poly1305@openssh.com") ||
	    !list_has(list[3], n[3], "chacha20-poly1305@openssh.com")) return fail(s, "server lacks chacha20-poly1305");
	if (!list_has(list[6], n[6], "none") || !list_has(list[7], n[7], "none")) return fail(s, "server requires compression");

	// Our ephemeral X25519 key, then KEX_ECDH_INIT
	s->cfg.random(s->cfg.random_ctx, s->eph_secret, 32);
	crypto_x25519_public_key(s->eph_public, s->eph_secret);
	uint8_t buf[64];
	writer w = { buf, sizeof buf, 0, false };
	w_u8(&w, MSG_KEX_ECDH_INIT);
	w_string(&w, s->eph_public, 32);
	s->state = SSH_KEXREPLY;
	return send_packet(s, buf, w.len);
}

// mpint encoding of the 32-byte shared secret, read big-endian (RFC 8731).
static size_t mpint32(uint8_t out[37], const uint8_t k[32])
{
	size_t skip = 0;
	while (skip < 32 && k[skip] == 0) skip++;
	size_t len = 32 - skip;
	bool high = len > 0 && (k[skip] & 0x80);
	put32(out, (uint32_t)(len + high));
	size_t at = 4;
	if (high) out[at++] = 0;
	memcpy(out + at, k + skip, len);
	return at + len;
}

static void hash_string(sha256_ctx *h, const void *d, size_t n)
{
	uint8_t len[4];
	put32(len, (uint32_t)n);
	sha256_update(h, len, 4);
	sha256_update(h, d, n);
}

// 64 bytes of key for one direction: HASH(K || H || letter || session_id),
// then extended with HASH(K || H || first 32 bytes).
static void derive_key(uint8_t out[64], const uint8_t *k, size_t klen, const uint8_t h[32],
                       char letter, const uint8_t session_id[32])
{
	sha256_ctx c;
	sha256_init(&c);
	sha256_update(&c, k, klen);
	sha256_update(&c, h, 32);
	sha256_update(&c, &letter, 1);
	sha256_update(&c, session_id, 32);
	sha256_final(&c, out);
	sha256_init(&c);
	sha256_update(&c, k, klen);
	sha256_update(&c, h, 32);
	sha256_update(&c, out, 32);
	sha256_final(&c, out + 32);
}

static int on_kex_reply(ssh_client *s, const uint8_t *payload, size_t plen)
{
	reader r = { payload + 1, plen - 1, false };
	size_t ks_len, qs_len, sig_len;
	const uint8_t *ks = r_string(&r, &ks_len);
	const uint8_t *qs = r_string(&r, &qs_len);
	const uint8_t *sig = r_string(&r, &sig_len);
	if (r.bad || qs_len != 32) return fail(s, "bad key exchange reply");

	// The host key must be the one we pinned.
	reader kr = { ks, ks_len, false };
	size_t t_len, pk_len;
	const uint8_t *type = r_string(&kr, &t_len);
	const uint8_t *pk = r_string(&kr, &pk_len);
	if (kr.bad || !str_is(type, t_len, "ssh-ed25519") || pk_len != 32) return fail(s, "host key is not ssh-ed25519");
	if (!s->cfg.trust_first_key && crypto_verify32(pk, s->cfg.host_key) != 0)
		return fail(s, "HOST KEY MISMATCH: not the Mac you set up");
	memcpy(s->server_key, pk, 32);
	sha256(s->server_key_hash, ks, ks_len);

	reader sr = { sig, sig_len, false };
	size_t st_len, sv_len;
	const uint8_t *stype = r_string(&sr, &st_len);
	const uint8_t *sv = r_string(&sr, &sv_len);
	if (sr.bad || !str_is(stype, st_len, "ssh-ed25519") || sv_len != 64) return fail(s, "bad host signature");

	uint8_t shared[32], zero[32] = {0};
	crypto_x25519(shared, s->eph_secret, qs);
	crypto_wipe(s->eph_secret, 32);
	if (crypto_verify32(shared, zero) == 0) return fail(s, "bad server key share");
	uint8_t k[37];
	size_t klen = mpint32(k, shared);
	crypto_wipe(shared, sizeof shared);

	// Exchange hash
	uint8_t h[32];
	sha256_ctx c;
	sha256_init(&c);
	hash_string(&c, VERSION_LINE, strlen(VERSION_LINE));
	hash_string(&c, s->v_s, s->v_s_len);
	hash_string(&c, s->i_c, s->i_c_len);
	hash_string(&c, s->i_s, s->i_s_len);
	hash_string(&c, ks, ks_len);
	hash_string(&c, s->eph_public, 32);
	hash_string(&c, qs, 32);
	sha256_update(&c, k, klen);
	sha256_final(&c, h);

	if (crypto_ed25519_check(sv, pk, h, 32) != 0) return fail(s, "host signature does not verify");

	memcpy(s->session_id, h, 32);
	derive_key(s->key_c2s, k, klen, h, 'C', s->session_id);
	derive_key(s->key_s2c, k, klen, h, 'D', s->session_id);
	crypto_wipe(k, sizeof k);

	uint8_t msg = MSG_NEWKEYS;
	if (send_packet(s, &msg, 1) != 0) return -1;
	s->enc_out = true;
	s->seq_out = 0;  // strict KEX
	s->state = SSH_NEWKEYS;
	return 0;
}

// ---------------------------------------------------------------- login and channel

static int send_service_request(ssh_client *s)
{
	uint8_t buf[64];
	writer w = { buf, sizeof buf, 0, false };
	w_u8(&w, MSG_SERVICE_REQUEST);
	w_cstr(&w, "ssh-userauth");
	s->state = SSH_SERVICE;
	return send_packet(s, buf, w.len);
}

static int send_password(ssh_client *s)
{
	uint8_t buf[512];
	writer w = { buf, sizeof buf, 0, false };
	w_u8(&w, MSG_USERAUTH_REQUEST);
	w_cstr(&w, s->cfg.user);
	w_cstr(&w, "ssh-connection");
	w_cstr(&w, "password");
	w_u8(&w, 0);
	w_cstr(&w, s->cfg.password);
	if (w.over) return fail(s, "user name or password too long");
	s->state = SSH_AUTH;
	int rc = send_packet(s, buf, w.len);
	crypto_wipe(buf, sizeof buf);
	return rc;
}

static int send_userauth(ssh_client *s)
{
	if (s->cfg.password) return send_password(s);
	uint8_t blob[51];
	writer bw = { blob, sizeof blob, 0, false };
	w_cstr(&bw, "ssh-ed25519");
	w_string(&bw, s->user_public, 32);

	// What gets signed: the session id, then the request up to the signature.
	uint8_t buf[512];
	writer w = { buf, sizeof buf, 0, false };
	w_string(&w, s->session_id, 32);
	size_t request_at = w.len;
	w_u8(&w, MSG_USERAUTH_REQUEST);
	w_cstr(&w, s->cfg.user);
	w_cstr(&w, "ssh-connection");
	w_cstr(&w, "publickey");
	w_u8(&w, 1);
	w_cstr(&w, "ssh-ed25519");
	w_string(&w, blob, bw.len);
	if (w.over) return fail(s, "user name too long");

	uint8_t sig[64];
	crypto_ed25519_sign(sig, s->user_secret, buf, w.len);
	uint8_t sigblob[83];
	writer sw = { sigblob, sizeof sigblob, 0, false };
	w_cstr(&sw, "ssh-ed25519");
	w_string(&sw, sig, 64);
	w_string(&w, sigblob, sw.len);
	if (w.over) return fail(s, "user name too long");

	s->state = SSH_AUTH;
	return send_packet(s, buf + request_at, w.len - request_at);
}

#define MAIN_CHANNEL  0   // our ids for the two channels
#define WATCH_CHANNEL 1

static int send_channel_open(ssh_client *s, uint32_t ours)
{
	uint8_t buf[64];
	writer w = { buf, sizeof buf, 0, false };
	w_u8(&w, MSG_CHANNEL_OPEN);
	w_cstr(&w, "session");
	w_u32(&w, ours);
	w_u32(&w, CHAN_WINDOW);
	w_u32(&w, CHAN_MAX_PACKET);
	if (ours == WATCH_CHANNEL) {
		s->watch_recv_window = CHAN_WINDOW;
		s->watch = WATCH_OPENING;
	} else {
		s->recv_window = CHAN_WINDOW;
		s->state = SSH_CHANNEL;
	}
	return send_packet(s, buf, w.len);
}

static int send_exec(ssh_client *s, uint32_t ours)
{
	uint8_t buf[2048];
	writer w = { buf, sizeof buf, 0, false };
	w_u8(&w, MSG_CHANNEL_REQUEST);
	w_u32(&w, ours == WATCH_CHANNEL ? s->watch_remote : s->remote_channel);
	w_cstr(&w, "exec");
	w_u8(&w, 1);
	w_cstr(&w, s->cfg.command);
	if (w.over) return fail(s, "command too long");
	if (ours == WATCH_CHANNEL) s->watch = WATCH_EXEC;
	else s->state = SSH_EXEC;
	return send_packet(s, buf, w.len);
}

static int send_watch_close(ssh_client *s)
{
	s->watch = WATCH_ENDED;
	if (s->watch_close_sent) return 0;
	uint8_t buf[5];
	buf[0] = MSG_CHANNEL_CLOSE;
	put32(buf + 1, s->watch_remote);
	s->watch_close_sent = true;
	return send_packet(s, buf, 5);
}

// The watch channel's command started: send it its one line, once the
// server gives it room (OpenSSH opens a session's window only after its
// command starts). A line bigger than one packet ends the channel.
static int send_watch_input(ssh_client *s)
{
	size_t n = strlen(s->cfg.watch_input);
	if (n == 0 || n > s->watch_max_packet || 9 + n > sizeof s->scratch) return send_watch_close(s);
	if (n > s->watch_send_window) {
		s->watch = WATCH_STARTING;
		return 0;
	}
	uint8_t *buf = s->scratch;
	buf[0] = MSG_CHANNEL_DATA;
	put32(buf + 1, s->watch_remote);
	put32(buf + 5, (uint32_t)n);
	memcpy(buf + 9, s->cfg.watch_input, n);
	s->watch_send_window -= (uint32_t)n;
	s->watch = WATCH_ON;
	return send_packet(s, buf, 9 + n);
}

static int flush_channel(ssh_client *s)
{
	while (s->state == SSH_OPEN && s->chan_out_len > 0 && s->send_window > 0) {
		size_t n = s->chan_out_len;
		if (n > s->send_window) n = s->send_window;
		if (n > s->remote_max_packet) n = s->remote_max_packet;
		if (n > 8192) n = 8192;
		uint8_t *buf = s->scratch;
		buf[0] = MSG_CHANNEL_DATA;
		put32(buf + 1, s->remote_channel);
		put32(buf + 5, (uint32_t)n);
		memcpy(buf + 9, s->chan_out, n);
		if (send_packet(s, buf, 9 + n) != 0) return -1;
		s->send_window -= (uint32_t)n;
		memmove(s->chan_out, s->chan_out + n, s->chan_out_len - n);
		s->chan_out_len -= n;
	}
	return 0;
}

static int send_close(ssh_client *s)
{
	if (s->close_sent) return 0;
	uint8_t buf[5];
	buf[0] = MSG_CHANNEL_CLOSE;
	put32(buf + 1, s->remote_channel);
	s->close_sent = true;
	return send_packet(s, buf, 5);
}

// Counts data the server sent us on a channel and tops its window up when
// half is used.
static int consumed(ssh_client *s, uint32_t ours, size_t n)
{
	bool watch = ours == WATCH_CHANNEL;
	uint32_t *window = watch ? &s->watch_recv_window : &s->recv_window;
	if (n > *window) return fail(s, "server overran the window");
	*window -= (uint32_t)n;
	if (*window < CHAN_WINDOW / 2 && !(watch && s->watch_close_sent)) {
		uint8_t buf[9];
		buf[0] = MSG_CHANNEL_WINDOW_ADJUST;
		put32(buf + 1, watch ? s->watch_remote : s->remote_channel);
		put32(buf + 5, CHAN_WINDOW - *window);
		*window = CHAN_WINDOW;
		return send_packet(s, buf, 9);
	}
	return 0;
}

// Whether `ours`, the channel a message is for, is one we opened.
static bool our_channel(const ssh_client *s, uint32_t ours)
{
	return ours == MAIN_CHANNEL || (ours == WATCH_CHANNEL && s->watch != WATCH_OFF);
}

// A message for the watch channel. Its output goes to on_watch. A refusal
// or a close ends only the watch channel; a malformed message or an overrun
// window still ends the connection.
static int on_watch_message(ssh_client *s, uint8_t type, reader *r)
{
	r_u32(r);   // our id, already checked
	switch (type) {
	case MSG_CHANNEL_OPEN_CONFIRMATION:
		if (s->watch != WATCH_OPENING) return fail(s, "unexpected channel confirmation");
		s->watch_remote = r_u32(r);
		s->watch_send_window = r_u32(r);
		s->watch_max_packet = r_u32(r);
		if (r->bad) return fail(s, "bad channel confirmation");
		return send_exec(s, WATCH_CHANNEL);
	case MSG_CHANNEL_OPEN_FAILURE:
		if (s->watch != WATCH_OPENING) return fail(s, "unexpected channel refusal");
		s->watch = WATCH_ENDED;
		s->watch_close_sent = true;   // it never opened, so there's nothing to close
		return 0;
	case MSG_CHANNEL_WINDOW_ADJUST: {
		uint32_t add = r_u32(r);
		if (r->bad) return fail(s, "bad window adjust");
		s->watch_send_window = (s->watch_send_window + add < s->watch_send_window) ? UINT32_MAX : s->watch_send_window + add;
		return s->watch == WATCH_STARTING ? send_watch_input(s) : 0;
	}
	case MSG_CHANNEL_DATA: {
		size_t n;
		const uint8_t *d = r_string(r, &n);
		if (r->bad) return fail(s, "bad channel data");
		if (consumed(s, WATCH_CHANNEL, n) != 0) return -1;
		if (s->watch == WATCH_ON && s->cfg.on_watch && n > 0) s->cfg.on_watch(s->cfg.data_ctx, d, n);
		return 0;
	}
	case MSG_CHANNEL_EXTENDED_DATA: {
		r_u32(r);
		size_t n;
		r_string(r, &n);
		if (r->bad) return fail(s, "bad channel data");
		return consumed(s, WATCH_CHANNEL, n);
	}
	case MSG_CHANNEL_EOF:
		return 0;
	case MSG_CHANNEL_CLOSE:
		return send_watch_close(s);
	case MSG_CHANNEL_REQUEST: {
		size_t n;
		r_string(r, &n);
		uint8_t want_reply = r_u8(r);
		if (r->bad) return fail(s, "bad channel request");
		if (want_reply && !s->watch_close_sent) {
			uint8_t buf[5];
			buf[0] = MSG_CHANNEL_FAILURE;
			put32(buf + 1, s->watch_remote);
			return send_packet(s, buf, 5);
		}
		return 0;
	}
	case MSG_CHANNEL_SUCCESS:
		return s->watch == WATCH_EXEC ? send_watch_input(s) : 0;
	case MSG_CHANNEL_FAILURE:
		return s->watch == WATCH_EXEC ? send_watch_close(s) : 0;
	default:
		return fail(s, "unexpected message from server");
	}
}

// Messages that can arrive at any point after login.
static int on_connection_message(ssh_client *s, uint8_t type, reader *r)
{
	if (type >= MSG_CHANNEL_OPEN_CONFIRMATION && type <= MSG_CHANNEL_FAILURE) {
		// Every channel message starts with our id for the channel.
		reader peek = *r;
		uint32_t ours = r_u32(&peek);
		if (peek.bad || !our_channel(s, ours)) return fail(s, "message for a channel we didn't open");
		if (ours == WATCH_CHANNEL) return on_watch_message(s, type, r);
	}
	switch (type) {
	case MSG_GLOBAL_REQUEST: {
		size_t n;
		r_string(r, &n);
		uint8_t want_reply = r_u8(r);
		if (r->bad) return fail(s, "bad global request");
		if (want_reply) {
			uint8_t msg = MSG_REQUEST_FAILURE;
			return send_packet(s, &msg, 1);
		}
		return 0;
	}
	case MSG_CHANNEL_WINDOW_ADJUST: {
		r_u32(r);
		uint32_t add = r_u32(r);
		if (r->bad) return fail(s, "bad window adjust");
		s->send_window = (s->send_window + add < s->send_window) ? UINT32_MAX : s->send_window + add;
		return flush_channel(s);
	}
	case MSG_CHANNEL_DATA: {
		r_u32(r);
		size_t n;
		const uint8_t *d = r_string(r, &n);
		if (r->bad) return fail(s, "bad channel data");
		if (consumed(s, MAIN_CHANNEL, n) != 0) return -1;
		if (s->cfg.on_data && n > 0) s->cfg.on_data(s->cfg.data_ctx, d, n);
		return 0;
	}
	case MSG_CHANNEL_EXTENDED_DATA: {   // the command's stderr: counted, not shown
		r_u32(r);
		r_u32(r);
		size_t n;
		r_string(r, &n);
		if (r->bad) return fail(s, "bad channel data");
		return consumed(s, MAIN_CHANNEL, n);
	}
	case MSG_CHANNEL_EOF:
		return 0;
	case MSG_CHANNEL_CLOSE:
		if (send_close(s) != 0) return -1;
		s->state = SSH_CLOSED;
		return 0;
	case MSG_CHANNEL_REQUEST: {
		r_u32(r);
		size_t n;
		const uint8_t *name = r_string(r, &n);
		uint8_t want_reply = r_u8(r);
		if (r->bad) return fail(s, "bad channel request");
		if (str_is(name, n, "exit-status")) s->exit_status = (int)r_u32(r);
		if (want_reply) {
			uint8_t buf[5];
			buf[0] = MSG_CHANNEL_FAILURE;
			put32(buf + 1, s->remote_channel);
			return send_packet(s, buf, 5);
		}
		return 0;
	}
	case MSG_CHANNEL_SUCCESS:
	case MSG_CHANNEL_FAILURE:
		return 0;
	case MSG_KEXINIT:
		return fail(s, "server asked to re-key; reconnecting");
	default:
		return fail(s, "unexpected message from server");
	}
}

static int on_packet(ssh_client *s, const uint8_t *payload, size_t plen)
{
	uint8_t type = payload[0];
	reader r = { payload + 1, plen - 1, false };

	if (type == MSG_DISCONNECT) {
		r_u32(&r);
		size_t n;
		const uint8_t *why = r_string(&r, &n);
		char msg[128];
		snprintf(msg, sizeof msg, "server disconnected: %.*s", (int)(n > 100 ? 100 : n), why ? (const char *)why : "");
		return fail(s, msg);
	}

	switch (s->state) {
	// Strict key exchange: nothing but the expected message until NEWKEYS.
	case SSH_KEXINIT:
		if (type != MSG_KEXINIT) return fail(s, "expected KEXINIT");
		return on_kexinit(s, payload, plen);
	case SSH_KEXREPLY:
		if (type != MSG_KEX_ECDH_REPLY) return fail(s, "expected key exchange reply");
		return on_kex_reply(s, payload, plen);
	case SSH_NEWKEYS:
		if (type != MSG_NEWKEYS) return fail(s, "expected NEWKEYS");
		s->enc_in = true;
		s->seq_in = 0;  // strict KEX
		return send_service_request(s);
	default:
		break;
	}

	if (type == MSG_IGNORE || type == MSG_DEBUG || type == MSG_UNIMPLEMENTED) return 0;

	switch (s->state) {
	case SSH_SERVICE:
		if (type != MSG_SERVICE_ACCEPT) return fail(s, "expected SERVICE_ACCEPT");
		if (s->cfg.trust_first_key) {
			s->state = SSH_HOSTKEY;   // nothing secret is sent until a person accepts the key
			return 0;
		}
		return send_userauth(s);
	case SSH_HOSTKEY:
		return fail(s, "unexpected message while checking the host key");
	case SSH_AUTH:
		if (type == MSG_USERAUTH_BANNER) return 0;
		if (type == MSG_USERAUTH_FAILURE) {
			size_t n;
			const uint8_t *methods = r_string(&r, &n);
			char msg[128];
			snprintf(msg, sizeof msg, "%s refused (the Mac allows: %.*s)",
			         s->cfg.password ? "password" : "login key", (int)(n > 60 ? 60 : n),
			         methods ? (const char *)methods : "");
			return fail(s, msg);
		}
		if (type != MSG_USERAUTH_SUCCESS) return fail(s, "unexpected login reply");
		return send_channel_open(s, MAIN_CHANNEL);
	case SSH_CHANNEL:
		if (type == MSG_CHANNEL_OPEN_FAILURE) return fail(s, "server refused the session channel");
		if (type == MSG_CHANNEL_OPEN_CONFIRMATION) {
			uint32_t ours = r_u32(&r);
			s->remote_channel = r_u32(&r);
			s->send_window = r_u32(&r);
			s->remote_max_packet = r_u32(&r);
			if (r.bad || ours != MAIN_CHANNEL || s->remote_max_packet == 0) return fail(s, "bad channel confirmation");
			return send_exec(s, MAIN_CHANNEL);
		}
		return on_connection_message(s, type, &r);
	case SSH_EXEC:
		if (type == MSG_CHANNEL_FAILURE) return fail(s, "server refused to run the command");
		if (type == MSG_CHANNEL_SUCCESS) {
			s->state = SSH_OPEN;
			if (s->cfg.watch_input && s->cfg.on_watch && send_channel_open(s, WATCH_CHANNEL) != 0) return -1;
			return flush_channel(s);
		}
		return on_connection_message(s, type, &r);
	case SSH_OPEN:
	case SSH_CLOSED:
		return on_connection_message(s, type, &r);
	default:
		return fail(s, "message in wrong state");
	}
}

// ---------------------------------------------------------------- public

void ssh_start(ssh_client *s, const ssh_config *cfg)
{
	memset(s, 0, sizeof *s);
	s->cfg = *cfg;
	s->exit_status = -1;
	s->state = SSH_VERSION;

	uint8_t seed[32];
	memcpy(seed, cfg->client_seed, 32);
	crypto_ed25519_key_pair(s->user_secret, s->user_public, seed);  // wipes seed

	static const char line[] = VERSION_LINE "\r\n";
	memcpy(s->out, line, sizeof line - 1);
	s->out_len = sizeof line - 1;
	send_kexinit(s);
}

size_t ssh_input_space(const ssh_client *s)
{
	return sizeof s->in - s->in_len;
}

int ssh_receive(ssh_client *s, const uint8_t *data, size_t size)
{
	if (s->state == SSH_FAILED) return -1;
	if (size > ssh_input_space(s)) return fail(s, "receive buffer full");
	memcpy(s->in + s->in_len, data, size);
	s->in_len += size;

	while (s->state == SSH_VERSION) {
		uint8_t *nl = memchr(s->in, '\n', s->in_len);
		if (!nl) {
			if (s->in_len > 255) return fail(s, "no SSH version line");
			return 0;
		}
		size_t line = (size_t)(nl - s->in) + 1;
		size_t text = line - 1;
		if (text > 0 && s->in[text - 1] == '\r') text--;
		if (text >= 8 && memcmp(s->in, "SSH-2.0-", 8) == 0) {
			if (text > sizeof s->v_s) return fail(s, "server version line too long");
			memcpy(s->v_s, s->in, text);
			s->v_s_len = text;
			s->state = SSH_KEXINIT;
		} else if (text >= 4 && memcmp(s->in, "SSH-", 4) == 0) {
			return fail(s, "server does not speak SSH 2.0");
		}
		memmove(s->in, s->in + line, s->in_len - line);
		s->in_len -= line;
	}

	for (;;) {
		if (s->state == SSH_FAILED) return -1;
		uint8_t *payload;
		size_t plen, used;
		int got = next_packet(s, &payload, &plen, &used);
		if (got < 0) return -1;
		if (got == 0) return 0;
		int rc = on_packet(s, payload, plen);
		memmove(s->in, s->in + used, s->in_len - used);
		s->in_len -= used;
		if (rc != 0) return -1;
	}
}

const uint8_t *ssh_output(const ssh_client *s, size_t *size)
{
	*size = s->out_len;
	return s->out;
}

void ssh_output_done(ssh_client *s, size_t size)
{
	if (size > s->out_len) size = s->out_len;
	memmove(s->out, s->out + size, s->out_len - size);
	s->out_len -= size;
}

int ssh_send(ssh_client *s, const uint8_t *data, size_t size)
{
	if (s->state != SSH_OPEN) return -1;
	if (size > sizeof s->chan_out - s->chan_out_len) return -1;
	memcpy(s->chan_out + s->chan_out_len, data, size);
	s->chan_out_len += size;
	return flush_channel(s);
}

bool ssh_watching(const ssh_client *s)
{
	return s->state == SSH_OPEN && s->watch == WATCH_ON;
}

int ssh_keepalive(ssh_client *s)
{
	if (s->state < SSH_SERVICE || s->state >= SSH_CLOSED) return -1;
	uint8_t msg[5] = { MSG_IGNORE, 0, 0, 0, 0 };
	return send_packet(s, msg, sizeof msg);
}

int ssh_accept_host_key(ssh_client *s)
{
	if (s->state != SSH_HOSTKEY) return -1;
	return send_userauth(s);
}

void ssh_fingerprint(const ssh_client *s, char out[52])
{
	memcpy(out, "SHA256:", 7);
	b64_encode(out + 7, s->server_key_hash, 32, 0);
}

void ssh_wipe(ssh_client *s)
{
	crypto_wipe(s, sizeof *s);
}
