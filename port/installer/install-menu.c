// SPDX-License-Identifier: GPL-2.0-only
/*
 * install-menu.c - full-screen console menus for the Cyano3DS installer
 *
 * The top screen is the kernel console (fbcon, rotated: 50 columns x 30 rows
 * with VGA8x8), so every screen is drawn directly to /dev/tty0 with a unified
 * full-screen D-pad menu model:
 *
 *   D-pad up/left     previous item
 *   D-pad down/right  next item
 *   A                 select highlighted item (also Enter)
 *   B                 go back (also Esc/Back)
 *
 * The port maps A to DPAD_CENTER (232) and B to BACK (158) in the device tree
 * (fix-buttons.py), so those are accepted next to BTN_A/BTN_B and Enter/Esc.
 *
 * Every menu clears the screen (\033[H\033[J) on draw so stale prompts never
 * stack and kernel messages cannot shift a cursor-up anchor.  An optional set
 * of --info lines displays a persistent compact card-status header at the top
 * of every screen.
 *
 * Nothing is printed to stdout except the answer token, so /init can do
 * `ANS=$(/bin/install-menu ...)`.  Only non-destructive prompts have a positive
 * timeout default (keeping unattended/CI boots working); every destructive
 * confirmation times out to "cancel".
 *
 * Usage:
 *   install-menu [--default MIB] [--info LINE]... [--timeout SEC] MIB...
 *   install-menu --ask-mode [--update] [--info LINE]... [--timeout SEC]
 *   install-menu --ask-verify [--info LINE]... [--timeout SEC]
 *   install-menu --ask-install MIB [--update] [--skip-verify]
 *                [--info LINE]... [--timeout SEC]
 *   install-menu --partmgr [--from-main] [--info LINE]... [--timeout SEC]
 *   install-menu --ask-refresh [--info LINE]... [--timeout SEC]
 *   install-menu --ask-wipe MIB [--info LINE]... [--timeout SEC]
 *   install-menu --ask-recreate MIB [--info LINE]... [--timeout SEC]
 *   install-menu --ask-delete [--info LINE]... [--timeout SEC]
 *   install-menu --ask-downgrade OLD NEW [--info LINE]... [--timeout SEC]
 *   install-menu --pause [--timeout SEC]
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <linux/input.h>

#define MAXSRC		8
#define MAXSIZES	16
#define MAXINFO		8
#define MAXBODY		6
#define MAXITEMS	16

static int src[MAXSRC], nsrc;
static int tty = -1;
static const char *info_lines[MAXINFO];
static int ninfo;

/* Raw console output: no newline appended, so escape sequences can be mixed
 * with text in one write. */
static void con_raw(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	int n;

	if (tty < 0)
		return;
	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	if ((size_t)n > sizeof(buf) - 1)
		n = (int)(sizeof(buf) - 1);
	(void)!write(tty, buf, (size_t)n);
}

/* Console output goes to the top screen only: stdout carries the answer. */
static void con(const char *fmt, ...)
{
	char buf[160];
	va_list ap;
	int n;

	if (tty < 0)
		return;
	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n > sizeof(buf) - 3)
		n = (int)(sizeof(buf) - 3);
	buf[n++] = '\n';
	buf[n] = '\0';
	(void)!write(tty, buf, (size_t)n);
}

/* Disable console echo so D-pad EV_KEY events do not print "^[[A" into menus. */
static void quiet_echo(int fd)
{
	struct termios t;

	if (!isatty(fd) || tcgetattr(fd, &t) < 0)
		return;
	t.c_lflag &= ~(ECHO | ECHOCTL);
	(void)tcsetattr(fd, TCSANOW, &t);
	(void)tcflush(fd, TCIFLUSH);
}

static double now_s(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void open_devices(void)
{
	int i;

	for (i = 0; i < MAXSRC; i++) {
		char path[64];
		int fd;

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd >= 0)
			src[nsrc++] = fd;
	}
}

/* Wait for the next key press.  Returns its code, or 0 when the deadline
 * passes with nothing pressed. */
static int next_key(double deadline)
{
	for (;;) {
		fd_set rfds;
		struct timeval tv;
		double left = deadline - now_s();
		int i, maxfd = -1, r;

		if (left <= 0)
			return 0;
		FD_ZERO(&rfds);
		for (i = 0; i < nsrc; i++) {
			FD_SET(src[i], &rfds);
			if (src[i] > maxfd)
				maxfd = src[i];
		}
		tv.tv_sec = (long)left;
		tv.tv_usec = (long)((left - tv.tv_sec) * 1e6);
		r = select(maxfd + 1, &rfds, NULL, NULL, &tv);
		if (r <= 0)
			continue;

		for (i = 0; i < nsrc; i++) {
			struct input_event ev;

			if (!FD_ISSET(src[i], &rfds))
				continue;
			while (read(src[i], &ev, sizeof(ev)) ==
			       (ssize_t)sizeof(ev)) {
				if (ev.type == EV_KEY && ev.value == 1)
					return ev.code;
			}
		}
	}
}

static int is_a(int key)
{
	return key == KEY_ENTER || key == KEY_KPENTER ||
	       key == BTN_A || key == 232;	/* DPAD_CENTER (A here) */
}

static int is_b(int key)
{
	return key == KEY_BACK || key == KEY_ESC || key == BTN_B;
}

struct menu_spec {
	const char *title;
	const char *body[MAXBODY];
	int nbody;
	const char *labels[MAXITEMS];
	const char *values[MAXITEMS];
	int nitems;
	int initial_sel;
	const char *on_b;		/* NULL = B is ignored (root menu) */
	const char *on_timeout;
	const char *footer;
	const char *timeout_hint;	/* optional extra footer line */
};

static void draw_menu(const struct menu_spec *m, int sel)
{
	int i;

	con_raw("\033[H\033[J");
	con("=== %s ===", m->title);
	for (i = 0; i < ninfo; i++)
		con("%s", info_lines[i]);
	con("----------------------------------------------");
	for (i = 0; i < m->nbody; i++)
		con("%s", m->body[i]);
	if (m->nbody > 0)
		con("");
	for (i = 0; i < m->nitems; i++) {
		if (i == sel)
			con("\033[7m> %-42s\033[0m", m->labels[i]);
		else
			con("  %s", m->labels[i]);
	}
	con("");
	con("%s", m->footer);
	if (m->timeout_hint)
		con("%s", m->timeout_hint);
}

static int run_menu(const struct menu_spec *m, int timeout)
{
	double deadline = now_s() + timeout;
	int sel = m->initial_sel;

	if (sel < 0 || sel >= m->nitems)
		sel = 0;
	draw_menu(m, sel);
	if (!nsrc)
		con("(no input device: auto in %ds)", timeout);

	for (;;) {
		int key = next_key(deadline);

		if (!key) {
			printf("%s\n", m->on_timeout);
			fflush(stdout);
			return 0;
		}
		if (key == KEY_UP || key == KEY_LEFT) {
			sel = (sel + m->nitems - 1) % m->nitems;
			draw_menu(m, sel);
		} else if (key == KEY_DOWN || key == KEY_RIGHT) {
			sel = (sel + 1) % m->nitems;
			draw_menu(m, sel);
		} else if (is_a(key)) {
			printf("%s\n", m->values[sel]);
			fflush(stdout);
			return 0;
		} else if (is_b(key) && m->on_b) {
			printf("%s\n", m->on_b);
			fflush(stdout);
			return 0;
		}
	}
}

static int ask_mode(int update, int timeout)
{
	struct menu_spec m;
	char hint[64];

	memset(&m, 0, sizeof(m));
	m.title = "Cyano3DS installer";
	m.labels[0] = update ? "Update Android (/system)" : "Install Android";
	m.values[0] = "install";
	m.labels[1] = "Partition manager";
	m.values[1] = "partmgr";
	m.labels[2] = "Power off";
	m.values[2] = "poweroff";
	m.nitems = 3;
	m.on_b = NULL;
	m.on_timeout = "install";
	m.footer = "UP/DOWN move  A=select";
	snprintf(hint, sizeof(hint), "No key: %s in %ds",
		 update ? "update" : "install", timeout);
	m.timeout_hint = hint;
	return run_menu(&m, timeout);
}

static int ask_size(const int *size, int n, int def, int timeout)
{
	struct menu_spec m;
	char lbl[MAXSIZES][32];
	char val[MAXSIZES][16];
	char def_str[16];
	int i, def_ok = 0, sel = 0;

	memset(&m, 0, sizeof(m));
	for (i = 0; i < n; i++) {
		if (size[i] == def) {
			sel = i;
			def_ok = 1;
		}
	}
	if (!def_ok)
		def = size[0];

	m.title = "Choose ext4 partition size";
	m.body[0] = "More space = more apps. Rest stays FAT32.";
	m.nbody = 1;
	for (i = 0; i < n; i++) {
		snprintf(lbl[i], sizeof(lbl[i]), "%4d MiB%s", size[i],
			 size[i] == def ? " (default)" : "");
		snprintf(val[i], sizeof(val[i]), "%d", size[i]);
		m.labels[i] = lbl[i];
		m.values[i] = val[i];
	}
	snprintf(def_str, sizeof(def_str), "%d", def);
	m.nitems = n;
	m.initial_sel = sel;
	m.on_b = "back";
	m.on_timeout = def_str;
	m.footer = "UP/DOWN move  A=select  B=back";
	return run_menu(&m, timeout);
}

static int ask_verify(int timeout)
{
	struct menu_spec m;

	memset(&m, 0, sizeof(m));
	m.title = "Verify release files?";
	m.body[0] = "Checks SHA256SUMS against the SD card.";
	m.body[1] = "Catches corrupt copies or mixed releases.";
	m.nbody = 2;
	m.labels[0] = "Verify SHA256SUMS (recommended)";
	m.values[0] = "verify";
	m.labels[1] = "Skip verification (faster)";
	m.values[1] = "skip";
	m.nitems = 2;
	m.on_b = "back";
	m.on_timeout = "verify";
	m.footer = "UP/DOWN move  A=select  B=back";
	return run_menu(&m, timeout);
}

static int ask_install(int mib, int update, int skip_verify, int timeout)
{
	struct menu_spec m;
	char line0[64], line1[64], line2[64];

	memset(&m, 0, sizeof(m));
	m.title = update ? "Confirm update" : "Confirm install";
	if (update) {
		snprintf(line0, sizeof(line0),
			 "Keep %d MiB ext4 & /data, refresh /system.", mib);
		m.body[m.nbody++] = line0;
	} else {
		snprintf(line0, sizeof(line0),
			 "Create %d MiB ext4 after FAT32.", mib);
		snprintf(line1, sizeof(line1),
			 "FAT32 files are not moved.");
		m.body[m.nbody++] = line0;
		m.body[m.nbody++] = line1;
	}
	snprintf(line2, sizeof(line2), "Checksums: %s",
		 skip_verify ? "SKIPPED" : "verify SHA256SUMS");
	m.body[m.nbody++] = line2;

	m.labels[0] = update ? "Start update" : "Start install";
	m.values[0] = "install";
	m.labels[1] = "Back";
	m.values[1] = "back";
	m.nitems = 2;
	m.on_b = "back";
	m.on_timeout = "cancel";
	m.footer = "UP/DOWN move  A=select  B=back";
	return run_menu(&m, timeout);
}

static int ask_partmgr(int from_main, int timeout)
{
	struct menu_spec m;

	memset(&m, 0, sizeof(m));
	m.title = "Cyano3DS partition manager";
	m.labels[0] = "Verify card checksums";
	m.values[0] = "verify";
	m.labels[1] = "Refresh /system";
	m.values[1] = "refresh";
	m.labels[2] = "Check ext4 (read-only)";
	m.values[2] = "check";
	m.labels[3] = "Wipe / reformat ext4";
	m.values[3] = "wipe";
	m.labels[4] = "Recreate ext4 at size";
	m.values[4] = "recreate";
	m.labels[5] = "Delete ext4 partition";
	m.values[5] = "delete";
	m.labels[6] = "Power off";
	m.values[6] = "poweroff";
	m.nitems = 7;
	m.on_b = from_main ? "back" : "exit";
	m.on_timeout = "exit";
	m.footer = from_main ? "UP/DOWN move  A=select  B=back"
			     : "UP/DOWN move  A=select  B=exit";
	return run_menu(&m, timeout);
}

enum { C_REFRESH, C_WIPE, C_RECREATE, C_DELETE };

/* Every destructive partition-manager action goes through this prompt.  A
 * timeout always cancels; only selecting the action with A confirms. */
static int ask_confirm(int kind, int mib, int timeout)
{
	struct menu_spec m;
	char line0[64];

	memset(&m, 0, sizeof(m));
	switch (kind) {
	case C_REFRESH:
		m.title = "Confirm refresh /system";
		m.body[m.nbody++] = "Refreshes /system; keeps ext4 and /data.";
		m.labels[0] = "Refresh /system";
		m.values[0] = "refresh";
		m.on_b = "cancel";
		break;
	case C_WIPE:
		m.title = "Confirm wipe ext4";
		snprintf(line0, sizeof(line0),
			 "Reformat %d MiB ext4 and reinstall.", mib);
		m.body[m.nbody++] = line0;
		m.body[m.nbody++] = "WARNING: ALL /data WILL BE LOST!";
		m.labels[0] = "Wipe ext4";
		m.values[0] = "wipe";
		m.on_b = "cancel";
		break;
	case C_RECREATE:
		m.title = "Confirm recreate ext4";
		snprintf(line0, sizeof(line0),
			 "Delete ext4 and create %d MiB ext4.", mib);
		m.body[m.nbody++] = line0;
		m.body[m.nbody++] = "WARNING: ALL /data WILL BE LOST!";
		m.labels[0] = "Recreate ext4";
		m.values[0] = "recreate";
		m.on_b = "back";
		break;
	default:
		m.title = "Confirm delete ext4";
		m.body[m.nbody++] = "Remove ext4; FAT32 grows to full card.";
		m.body[m.nbody++] = "WARNING: ALL /data WILL BE LOST!";
		m.labels[0] = "Delete ext4";
		m.values[0] = "delete";
		m.on_b = "cancel";
		break;
	}
	m.labels[1] = "Back";
	m.values[1] = m.on_b;
	m.nitems = 2;
	m.on_timeout = "cancel";
	m.footer = "UP/DOWN move  A=select  B=back";
	return run_menu(&m, timeout);
}

/* Switching from a newer Android release to an older one (CM7 API 10 ->
 * CM6 API 8) makes the existing /data incompatible, so the installer must
 * wipe it.  This is destructive: default to cancel, B cancels, and a timeout
 * always cancels. */
static int ask_downgrade(int old_api, int new_api, int timeout)
{
	struct menu_spec m;
	char line0[64], line1[64];

	memset(&m, 0, sizeof(m));
	m.title = "WARNING: Android downgrade";
	snprintf(line0, sizeof(line0), "Installed Android: API %d", old_api);
	snprintf(line1, sizeof(line1), "Card release: API %d (older)", new_api);
	m.body[m.nbody++] = line0;
	m.body[m.nbody++] = line1;
	m.body[m.nbody++] = "Downgrading ERASES ALL /data!";
	m.body[m.nbody++] = "Apps, settings and saves are lost.";
	m.labels[0] = "Cancel (keep current /data)";
	m.values[0] = "cancel";
	m.labels[1] = "Erase /data and downgrade";
	m.values[1] = "downgrade";
	m.nitems = 2;
	m.initial_sel = 0;
	m.on_b = "cancel";
	m.on_timeout = "cancel";
	m.footer = "UP/DOWN move  A=select  B=cancel";
	return run_menu(&m, timeout);
}

/* Wait for a button press without clearing the screen, so the user can read
 * action output before returning to a menu. */
static int ask_pause(int timeout)
{
	double deadline = now_s() + timeout;

	con("");
	con("Press A or B to continue...");
	for (;;) {
		int key = next_key(deadline);

		if (!key || is_a(key) || is_b(key)) {
			printf("ok\n");
			fflush(stdout);
			return 0;
		}
	}
}

/* Strict positive integer for option values: atoi("--timeout") or atoi("0")
 * would silently consume the wrong argv and hide a typo in a prompt command. */
static int parse_pos_int(const char *s)
{
	char *end;
	long v;

	if (!s || *s < '0' || *s > '9')
		return -1;
	errno = 0;
	v = strtol(s, &end, 10);
	if (errno || *end || v < 1 || v > INT_MAX)
		return -1;
	return (int)v;
}

static int usage(void)
{
	fprintf(stderr, "usage: install-menu [--default MIB] [--info LINE]... "
		"[--timeout SEC] MIB...\n"
		"       install-menu --ask-mode [--update] [--info LINE]... "
		"[--timeout SEC]\n"
		"       install-menu --ask-verify [--info LINE]... "
		"[--timeout SEC]\n"
		"       install-menu --ask-install MIB [--update] "
		"[--skip-verify] [--info LINE]... [--timeout SEC]\n"
		"       install-menu --partmgr [--from-main] [--info LINE]... "
		"[--timeout SEC]\n"
		"       install-menu --ask-refresh|--ask-delete "
		"[--info LINE]... [--timeout SEC]\n"
		"       install-menu --ask-wipe|--ask-recreate MIB "
		"[--info LINE]... [--timeout SEC]\n"
		"       install-menu --ask-downgrade OLD_API NEW_API "
		"[--info LINE]... [--timeout SEC]\n"
		"       install-menu --pause [--timeout SEC]\n");
	return 2;
}

int main(int argc, char **argv)
{
	int size[MAXSIZES], n = 0, def = 0;
	int a, timeout = 30, mode = 0, ask_install_mib = 0;
	int update = 0, skip_verify = 0, from_main = 0;
	int confirm_mib = 0, confirm_kind = C_REFRESH;
	int downgrade_old = 0, downgrade_new = 0;

	/* mode: 0 = size list, 1 = ask-verify, 2 = ask-install, 3 = ask-mode,
	 *       4 = partmgr actions, 5 = destructive confirmation, 6 = pause,
	 *       7 = ask-downgrade. */
	for (a = 1; a < argc; a++) {
		if (!strcmp(argv[a], "--ask-verify")) {
			mode = 1;
		} else if (!strcmp(argv[a], "--ask-install")) {
			if (a + 1 >= argc ||
			    (ask_install_mib = parse_pos_int(argv[a + 1])) < 0)
				return usage();
			mode = 2;
			a++;
		} else if (!strcmp(argv[a], "--ask-mode")) {
			mode = 3;
		} else if (!strcmp(argv[a], "--partmgr")) {
			mode = 4;
		} else if (!strcmp(argv[a], "--ask-refresh")) {
			mode = 5;
			confirm_kind = C_REFRESH;
		} else if (!strcmp(argv[a], "--ask-wipe")) {
			if (a + 1 >= argc ||
			    (confirm_mib = parse_pos_int(argv[a + 1])) < 0)
				return usage();
			mode = 5;
			confirm_kind = C_WIPE;
			a++;
		} else if (!strcmp(argv[a], "--ask-recreate")) {
			if (a + 1 >= argc ||
			    (confirm_mib = parse_pos_int(argv[a + 1])) < 0)
				return usage();
			mode = 5;
			confirm_kind = C_RECREATE;
			a++;
		} else if (!strcmp(argv[a], "--ask-delete")) {
			mode = 5;
			confirm_kind = C_DELETE;
		} else if (!strcmp(argv[a], "--ask-downgrade")) {
			if (a + 2 >= argc ||
			    (downgrade_old = parse_pos_int(argv[a + 1])) < 0 ||
			    (downgrade_new = parse_pos_int(argv[a + 2])) < 0)
				return usage();
			mode = 7;
			a += 2;
		} else if (!strcmp(argv[a], "--pause")) {
			mode = 6;
		} else if (!strcmp(argv[a], "--update")) {
			update = 1;
		} else if (!strcmp(argv[a], "--skip-verify")) {
			skip_verify = 1;
		} else if (!strcmp(argv[a], "--from-main")) {
			from_main = 1;
		} else if (!strcmp(argv[a], "--info")) {
			if (a + 1 >= argc || ninfo >= MAXINFO)
				return usage();
			info_lines[ninfo++] = argv[++a];
		} else if (!strcmp(argv[a], "--default")) {
			if (a + 1 >= argc ||
			    (def = parse_pos_int(argv[a + 1])) < 0)
				return usage();
			a++;
		} else if (!strcmp(argv[a], "--timeout")) {
			if (a + 1 >= argc ||
			    (timeout = parse_pos_int(argv[a + 1])) < 0)
				return usage();
			a++;
		} else {
			int v = parse_pos_int(argv[a]);

			if (v < 0 || n >= MAXSIZES)
				return usage();
			size[n++] = v;
		}
	}
	if (!n && !mode)
		return usage();

	tty = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	if (tty < 0)
		tty = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	quiet_echo(tty);
	open_devices();

	if (mode == 1)
		return ask_verify(timeout);
	if (mode == 2)
		return ask_install(ask_install_mib, update, skip_verify, timeout);
	if (mode == 3)
		return ask_mode(update, timeout);
	if (mode == 4)
		return ask_partmgr(from_main, timeout);
	if (mode == 5)
		return ask_confirm(confirm_kind, confirm_mib, timeout);
	if (mode == 6)
		return ask_pause(timeout);
	if (mode == 7)
		return ask_downgrade(downgrade_old, downgrade_new, timeout);

	return ask_size(size, n, def, timeout);
}
