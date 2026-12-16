// Runs the app's SSH and pager code on the Mac, for testing without a Playdate.
//
//   harness <config.txt> <seconds> [line]...
//       Sends each line to the command's input once it runs, and prints what
//       the command writes back.
//
//   harness <config.txt> <seconds> --pager [T:action]...
//       Runs the pager and prints the waiting list each time it changes.
//       Actions at T seconds name a listed terminal's address: aADDR
//       approves it, dADDR denies it, rADDR prints its screen, pNADDR picks
//       option N from the menu on the screen last read, yADDR and nADDR
//       reply yes or no to a finished agent, sADDR sends the suggested reply
//       in the input box on the screen last read.
//       Example: 3:rt1s 4:at1s 15:dt1s 20:rt1w 22:p3t1w 30:yt1v 35:st1v
//       Events come on a second channel, as on the Playdate; with
//       HARNESS_POLL set it polls the list instead. Each list request and
//       each line on the watch channel is counted and printed at the end.
//
//   harness <config.txt> <seconds> --pair <keys file> [--password]
//       Runs first-time setup: accepts the host key after printing its
//       fingerprint, runs the setup script with <keys file> in place of
//       ~/.ssh/authorized_keys, and prints the config it would save. Logs in
//       with config.txt's key, or with a password typed here (--password).
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "pager.h"
#include "pair.h"
#include "b64.h"
#include "ssh.h"

static ssh_client s;
static pager pg;
static pairing pr;
static bool pager_mode, pair_mode;
static int lists_asked, watch_lines;

static void mac_random(void *ctx, uint8_t *out, size_t n) { (void)ctx; arc4random_buf(out, n); }

static void on_data(void *ctx, const uint8_t *d, size_t n)
{
	(void)ctx;
	if (getenv("HARNESS_DEBUG")) fprintf(stderr, "[data %zu: %.*s]\n", n, (int)(n < 80 ? n : 80), (const char *)d);
	if (pair_mode) { fwrite(d, 1, n, stdout); fflush(stdout); pair_data(&pr, d, n); }
	else if (pager_mode) pager_data(&pg, d, n);
	else { fwrite(d, 1, n, stdout); fflush(stdout); }
}

static void on_watch(void *ctx, const uint8_t *d, size_t n)
{
	(void)ctx;
	for (size_t i = 0; i < n; i++) watch_lines += d[i] == '\n';
	if (getenv("HARNESS_DEBUG")) fprintf(stderr, "[watch %zu: %.*s]\n", n, (int)(n < 80 ? n : 80), (const char *)d);
	pager_watch_data(&pg, d, n);
}

static void pair_send(void *ctx, const char *d, size_t n)
{
	(void)ctx;
	fprintf(stderr, "[sending our public key]\n");
	ssh_send(&s, (const uint8_t *)d, n);
}

static void pager_send(void *ctx, const char *d, size_t n)
{
	(void)ctx;
	if (ssh_send(&s, (const uint8_t *)d, n) != 0) fprintf(stderr, "[pager send failed]\n");
}

static const char *state_name(ssh_state st)
{
	static const char *names[] = { "version", "kexinit", "kexreply", "newkeys", "service", "hostkey", "auth",
	                               "channel", "exec", "open", "closed", "failed" };
	return names[st];
}

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void print_list(void)
{
	printf("--- %d waiting of %d agents\n", pg.count, pg.agents);
	for (int i = 0; i < pg.count; i++) {
		pager_item *it = &pg.items[i];
		printf("  [%d] %s %s | %s | %s: %s%s%s turn %llu\n", i, it->address, it->app, it->title, it->kind, it->msg,
		       it->finished ? " (finished)" : "", it->answered ? " (answered)" : "", (unsigned long long)it->turn);
	}
	fflush(stdout);
}

int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "usage: harness <config.txt> <seconds> [--pager] [args]...\n"); return 2; }
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	char text[2048];
	size_t n = fread(text, 1, sizeof text, f);
	fclose(f);
	app_config cfg;
	const char *bad = config_parse(&cfg, text, n);
	if (bad) { fprintf(stderr, "config: %s\n", bad); return 1; }
	int first_arg = 3;
	if (argc > 3 && strcmp(argv[3], "--pager") == 0) { pager_mode = true; first_arg = 4; }
	char command[2048], password[128] = "";
	if (argc > 4 && strcmp(argv[3], "--pair") == 0) {
		pair_mode = true;
		first_arg = argc;
		pair_command(command, sizeof command, argv[4]);
		if (argc > 5 && strcmp(argv[5], "--password") == 0) {
			char *pw = getpass("Mac password: ");
			snprintf(password, sizeof password, "%s", pw ? pw : "");
		}
	}

	struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *ai;
	char port[8];
	snprintf(port, sizeof port, "%d", cfg.port);
	if (getaddrinfo(cfg.host, port, &hints, &ai) != 0) { fprintf(stderr, "cannot resolve %s\n", cfg.host); return 1; }
	int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
	if (fd < 0 || connect(fd, ai->ai_addr, ai->ai_addrlen) != 0) { perror("connect"); return 1; }
	freeaddrinfo(ai);

	ssh_config sc = { .user = cfg.user, .command = cfg.command, .random = mac_random, .on_data = on_data };
	memcpy(sc.host_key, cfg.host_key, 32);
	memcpy(sc.client_seed, cfg.key, 32);
	if (pager_mode && !getenv("HARNESS_POLL")) {
		sc.watch_input = PAGER_WATCH_REQUEST;
		sc.on_watch = on_watch;
	}
	if (pair_mode) {
		sc.command = command;
		sc.trust_first_key = true;
		if (password[0]) sc.password = password;
		uint8_t noise[32];
		arc4random_buf(noise, sizeof noise);
		pair_init(&pr, noise, pair_send, NULL);
	}
	ssh_start(&s, &sc);
	pager_init(&pg, pager_send, NULL);

	double start = now(), until = start + atof(argv[2]);
	ssh_state last = s.state;
	bool started = false;
	int done_actions = 0, note_seen = 0, screen_seen = 0;
	char last_list[4096] = "";
	fprintf(stderr, "[%s]\n", state_name(s.state));
	while (now() < until && s.state != SSH_FAILED && s.state != SSH_CLOSED) {
		size_t out_len;
		const uint8_t *out = ssh_output(&s, &out_len);
		if (out_len > 0) {
			ssize_t w = write(fd, out, out_len);
			if (w < 0) { perror("write"); break; }
			ssh_output_done(&s, (size_t)w);
		}
		struct pollfd p = { fd, POLLIN, 0 };
		if (poll(&p, 1, 50) > 0) {
			uint8_t buf[16384];
			size_t room = ssh_input_space(&s);
			ssize_t r = read(fd, buf, room < sizeof buf ? room : sizeof buf);
			if (r <= 0) { fprintf(stderr, "[socket closed]\n"); break; }
			ssh_receive(&s, buf, (size_t)r);
		}
		if (s.state != last) { fprintf(stderr, "[%s]\n", state_name(s.state)); last = s.state; }
		if (s.state == SSH_HOSTKEY) {
			char fp[52];
			ssh_fingerprint(&s, fp);
			fprintf(stderr, "[host key %s: accepting]\n", fp);
			ssh_accept_host_key(&s);
			memset(password, 0, sizeof password);
		}
		if (pair_mode) continue;
		if (s.state != SSH_OPEN || started) {
			if (!pager_mode || s.state != SSH_OPEN) continue;
		} else {
			started = true;
			if (pager_mode) pager_start(&pg);
			else for (int i = first_arg; i < argc; i++) {
				ssh_send(&s, (const uint8_t *)argv[i], strlen(argv[i]));
				ssh_send(&s, (const uint8_t *)"\n", 1);
			}
		}

		// Pager mode: print changes, run due actions.
		bool was_asking = pg.list_id != 0;
		pager_tick(&pg, (uint32_t)((now() - start) * 1000), ssh_watching(&s));
		if (!was_asking && pg.list_id != 0) lists_asked++;
		char list[4096];
		size_t at = 0;
		at += (size_t)snprintf(list + at, sizeof list - at, "%d/%d", pg.count, pg.agents);
		for (int i = 0; i < pg.count && at < sizeof list; i++)
			at += (size_t)snprintf(list + at, sizeof list - at, "|%s%s%llu%d%d", pg.items[i].address, pg.items[i].msg,
			                       (unsigned long long)pg.items[i].status_ms, pg.items[i].answered, pg.items[i].finished);
		if (pg.have_list && strcmp(list, last_list) != 0) {
			strcpy(last_list, list);
			printf("[%.1fs] ", now() - start);
			print_list();
		}
		if (pg.note_serial != note_seen) { note_seen = pg.note_serial; printf("[%.1fs] note: %s\n", now() - start, pg.note); }
		if (pg.screen_serial != screen_seen) {
			screen_seen = pg.screen_serial;
			printf("[%.1fs] screen of %s:\n%s\n--- end of screen\n", now() - start, pg.screen_of, pg.screen);
		}
		while (first_arg + done_actions < argc) {
			const char *a = argv[first_arg + done_actions];
			double t = atof(a);
			if (now() - start < t) break;
			const char *colon = strchr(a, ':');
			if (colon) {
				// Actions name a terminal address, never a list position, so a
				// test can't answer a real agent that happens to be first.
				int idx = -1, option = 0;
				const char *addr = colon + 2;
				if (colon[1] == 'p' && addr[0] >= '1' && addr[0] <= '9') option = *addr++ - '0';
				for (int i = 0; i < pg.count; i++)
					if (strcmp(pg.items[i].address, addr) == 0) idx = i;
				printf("[%.1fs] action %s%s\n", now() - start, colon + 1, idx < 0 ? " (not waiting)" : "");
				if (idx >= 0 && colon[1] == 'a') pager_answer(&pg, idx, true);
				else if (idx >= 0 && colon[1] == 'd') pager_answer(&pg, idx, false);
				else if (idx >= 0 && colon[1] == 'r') pager_read_screen(&pg, idx);
				else if (idx >= 0 && colon[1] == 'y') pager_reply(&pg, idx, "yes");
				else if (idx >= 0 && colon[1] == 'n') pager_reply(&pg, idx, "no");
				else if (idx >= 0 && colon[1] == 's') {
					char text[PAGER_SUGGESTION];
					size_t at;
					if (!pager_find_suggestion(pg.screen, text, sizeof text, &at)) printf("  no suggestion on the screen last read\n");
					else { printf("  suggestion: %s\n", text); pager_accept(&pg, idx, text); }
				}
				else if (idx >= 0 && colon[1] == 'p') {
					pager_options o;
					if (!pager_find_options(pg.screen, &o)) printf("  no menu on the screen last read\n");
					else if (option > o.count) printf("  only %d options\n", o.count);
					else {
						printf("  menu: %d options, cursor on %d; picking %d (%s)\n", o.count, o.cursor + 1, option,
						       o.label[option - 1]);
						pager_pick(&pg, idx, o.cursor, option - 1, o.label[option - 1]);
					}
				}
			}
			done_actions++;
		}
	}
	if (pair_mode) {
		if (pr.done) {
			char hk[65], key[65];
			for (int i = 0; i < 32; i++) { sprintf(hk + 2*i, "%02x", s.server_key[i]); sprintf(key + 2*i, "%02x", pr.key_seed[i]); }
			printf("--- would save config.txt:\nhost=%s\nport=%d\nuser=%s\ncommand=%s connect\nhostkey=%s\nkey=<%zu hex digits>\n",
			       cfg.host, cfg.port, cfg.user, pr.hc_path, hk, strlen(key));
			char path[1100];
			snprintf(path, sizeof path, "%s.config.txt", argv[4]);
			FILE *o = fopen(path, "w");
			if (o) {
				fprintf(o, "host=%s\nport=%d\nuser=%s\ncommand=%s connect\nhostkey=%s\nkey=%s\n",
				        cfg.host, cfg.port, cfg.user, pr.hc_path, hk, key);
				fclose(o);
				printf("--- saved to %s\n", path);
			}
		} else {
			printf("--- setup did not finish: %s\n", pr.error[0] ? pr.error : "no OK from the Mac");
		}
		pair_wipe(&pr);
	}
	if (pager_mode) {
		static const char *watch_names[] = { "off", "opening", "exec", "starting", "on", "ended" };
		fprintf(stderr, "[watch channel %s; %d list requests, %d watch lines in %.0f s]\n", watch_names[s.watch],
		        lists_asked, watch_lines, now() - start);
	}
	bool failed = s.state == SSH_FAILED;
	if (failed) fprintf(stderr, "[failed: %s]\n", s.error);
	if (s.exit_status >= 0) fprintf(stderr, "[exit status %d]\n", s.exit_status);
	ssh_wipe(&s);
	close(fd);
	return failed ? 1 : 0;
}
