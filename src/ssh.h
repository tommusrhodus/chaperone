// A minimal SSH-2 client: just enough to log in with one Ed25519 key and
// run one command, then pass bytes to and from it. Optionally it runs the
// same command a second time on a second channel, sends it one line, and
// only listens to it after that (the "watch" channel).
//
// It speaks exactly one set of algorithms, which OpenSSH 9.6 and later offer:
//   key exchange  curve25519-sha256 with strict KEX (kex-strict-c-v00@openssh.com)
//   host key      ssh-ed25519, pinned: any other key is refused (unless
//                 trust_first_key: then it pauses for a person to check it)
//   cipher        chacha20-poly1305@openssh.com
//   user auth     publickey, ssh-ed25519; or password, for first setup
//
// It does no I/O of its own. Feed it bytes from the socket with ssh_receive,
// send what ssh_output returns, and read the command's output through the
// on_data callback.
#ifndef SSH_H
#define SSH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SSH_IN_SIZE   (64 * 1024)
#define SSH_OUT_SIZE  (40 * 1024)
#define SSH_CHAN_SIZE (16 * 1024)
#define SSH_MAX_DATA  8192          // the most channel data sent in one packet

typedef void (*ssh_random_fn)(void *ctx, uint8_t *out, size_t size);
typedef void (*ssh_data_fn)(void *ctx, const uint8_t *data, size_t size);

typedef struct {
	const char   *user;
	const char   *command;
	uint8_t       host_key[32];    // the server's Ed25519 public key
	uint8_t       client_seed[32]; // our Ed25519 private key seed
	const char   *password;        // if set, log in with this instead of the key
	bool          trust_first_key; // don't check host_key: pause in SSH_HOSTKEY instead
	ssh_random_fn random;
	void         *random_ctx;
	ssh_data_fn   on_data;         // the command's standard output
	void         *data_ctx;
	// The watch channel, if both are set: once the command runs, it's started
	// again on a second channel and sent watch_input; that copy's output goes
	// to on_watch (with data_ctx). If the server refuses or ends it, the first
	// channel carries on.
	const char   *watch_input;
	ssh_data_fn   on_watch;
} ssh_config;

typedef enum {
	WATCH_OFF,      // not asked for, or not started yet
	WATCH_OPENING,  // waiting for the second channel
	WATCH_EXEC,     // waiting for its command to start
	WATCH_STARTING, // running; waiting for room to send watch_input
	WATCH_ON,       // running; watch_input was sent
	WATCH_ENDED,    // refused or closed
} ssh_watch_state;

typedef enum {
	SSH_VERSION,   // waiting for the server's version line
	SSH_KEXINIT,   // waiting for the server's KEXINIT
	SSH_KEXREPLY,  // waiting for the key exchange reply
	SSH_NEWKEYS,   // waiting for the server's NEWKEYS
	SSH_SERVICE,   // waiting for ssh-userauth to be accepted
	SSH_HOSTKEY,   // paused: a person must accept the host key (ssh_accept_host_key)
	SSH_AUTH,      // waiting for the login result
	SSH_CHANNEL,   // waiting for the session channel
	SSH_EXEC,      // waiting for the command to start
	SSH_OPEN,      // the command is running
	SSH_CLOSED,    // the command ended or the server closed the channel
	SSH_FAILED,    // see error
} ssh_state;

typedef struct {
	uint32_t remote;        // the server's id for it
	uint32_t send_window;   // bytes we may still send
	uint32_t max_packet;
	uint32_t recv_window;   // bytes the server may still send
	bool     close_sent;
} ssh_channel;

typedef struct {
	ssh_config cfg;
	ssh_state  state;
	char       error[128];

	// Key exchange
	char     v_s[256];
	size_t   v_s_len;
	uint8_t  i_c[512];
	size_t   i_c_len;
	uint8_t  i_s[4096];
	size_t   i_s_len;
	uint8_t  eph_secret[32];
	uint8_t  eph_public[32];
	uint8_t  session_id[32];
	uint8_t  server_key[32];       // the host key the server presented
	uint8_t  server_key_hash[32];  // SHA-256 of its blob, for the fingerprint
	uint8_t  key_c2s[64];
	uint8_t  key_s2c[64];
	bool     enc_out;
	bool     enc_in;
	uint32_t seq_out;
	uint32_t seq_in;

	// Our login key
	uint8_t  user_secret[64];
	uint8_t  user_public[32];

	// Bytes from and to the socket
	uint8_t  in[SSH_IN_SIZE];
	size_t   in_len;
	uint8_t  out[SSH_OUT_SIZE];
	size_t   out_len;

	// The command's channel, and the watch channel. Our ids for them are
	// their places here.
	ssh_channel     chan[2];
	ssh_watch_state watch;
	uint8_t  chan_out[SSH_CHAN_SIZE];   // waiting for the first one's window to open
	size_t   chan_out_len;
	uint8_t  scratch[9 + SSH_MAX_DATA]; // one outgoing data packet's payload
	int      exit_status;               // -1 until the server reports it
} ssh_client;

// Starts the connection: queues our version line and KEXINIT.
void ssh_start(ssh_client *s, const ssh_config *cfg);

// How many bytes ssh_receive can take right now.
size_t ssh_input_space(const ssh_client *s);

// Feeds bytes read from the socket. Returns 0, or -1 when the
// connection failed (state SSH_FAILED, reason in error).
int ssh_receive(ssh_client *s, const uint8_t *data, size_t size);

// Bytes waiting to be written to the socket, and how many were written.
const uint8_t *ssh_output(const ssh_client *s, size_t *size);
void ssh_output_done(ssh_client *s, size_t size);

// Queues bytes for the command's standard input. Returns 0, or -1 when
// the channel is not open or its queue is full.
int ssh_send(ssh_client *s, const uint8_t *data, size_t size);

// True while the watch channel runs and the first channel is open.
bool ssh_watching(const ssh_client *s);

// Sends an empty message so the link doesn't look idle (once keys are set).
int ssh_keepalive(ssh_client *s);

// In SSH_HOSTKEY: the person checked the fingerprint, so log in.
int ssh_accept_host_key(ssh_client *s);

// "SHA256:..." as ssh-keygen -l shows it. out needs 52 bytes.
void ssh_fingerprint(const ssh_client *s, char out[52]);

// Erases keys. Call when done with the connection.
void ssh_wipe(ssh_client *s);

#endif
