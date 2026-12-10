// SPDX-License-Identifier: GPL-2.0-only
/*
 * install-menu.c - console prompts for the Cyano3DS installer
 *
 * The installer used to write one fixed partition size that was copied into
 * its /init at build time.  The card's free space, the console (Old 3DS vs
 * New 3DS) and what the user wants to install differ, so the installer now
 * ships one ext4 image per offered size (ext4-<MiB>.img.gz) and this tool
 * asks which one to use before anything on the card is touched.
 *
 * The top screen is the kernel console (fbcon, rotated: about 30 columns and
 * 25 rows), so the prompts are plain text written straight to /dev/tty0.
 * The size list is redrawn on every key press by homing the cursor and
 * clearing the screen (ESC[H, ESC[J), with the selected row in reverse
 * video, like a normal console menu.  Anchoring the redraw with cursor-up
 * does not work: the pad driver prints a kernel line on every key event, and
 * a console message between two draws moves the cursor and leaves a duplicate
 * copy of the list.  Keys come from /dev/input/event* directly, because the
 * installer runs long before Android:
 *
 *   D-pad up/left     previous size
 *   D-pad down/right  next size
 *   A                 accept (also Start/Enter)
 *   B                 accept the default (also Esc/Select)
 *
 * The port maps A to DPAD_CENTER (232) and B to BACK (158) in the device tree
 * (fix-buttons.py), so those are accepted next to BTN_A/BTN_B and Enter/Esc.
 *
 * Nothing is printed to stdout except the answer, so /init can do
 * `SIZE=$(/bin/install-menu ...)`.  If no input device answers within the
 * timeout the default is used, which keeps unattended (emulator/CI) installs
 * working.  The exception is --ask-install: changing the card is destructive,
 * so its timeout answer is "cancel".
 *
 * Usage:
 *   install-menu [--default MIB] [--timeout SEC] MIB...
 *   install-menu --ask-verify [--timeout SEC]
 *   install-menu --ask-install MIB [--update] [--timeout SEC]
 *
 * --ask-verify prints "verify" (A/Enter, or timeout) or "skip" (B/Esc) so the
 * installer can ask before hashing a few hundred MiB on the slow ARM11.
 *
 * --ask-install is the commit point: it prints "install" only for A/Enter,
 * and "cancel" for B/Esc or a timeout.  --update describes a re-run, which
 * refreshes /system and keeps /data.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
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

static int src[MAXSRC], nsrc;
static int tty = -1;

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
	if (n > 0)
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
	buf[n++] = '\n';
	buf[n] = '\0';
	(void)!write(tty, buf, (size_t)n);
}

/* The VT keyboard layer also sees the pad's D-pad keys (ctr_extrapad feeds
 * EV_KEY), so it queues ESC [ A up-arrow sequences to the console tty on
 * every press.  With the default echo on those were printed as literal
 * "^[[A" lines right inside the menu; echo off leaves the console output we
 * write ourselves untouched. */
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

/* Draw the size list, redrawing it in place on every call.  Appending one
 * line per key press ("> 256 MiB" under the list) turned the menu into a
 * growing transcript and pushed the log off the 25-line console, so the
 * screen is cleared and the block drawn again at the top: that is what makes
 * it behave like a normal menu.
 *
 * A redraw anchored with "cursor up N lines" is not reliable here: the pad
 * driver prints a kernel line on every key event (and a console message
 * arriving between two draws moves the cursor and scrolls), which shifted
 * the anchor and left a duplicate copy of the list on screen.  Homing the
 * cursor and erasing gives a fixed anchor that printk cannot move. */
static void draw(const int *size, int n, int sel, int def)
{
	int i;

	con_raw("\033[H\033[J");
	con("Cyano3DS installer");
	con("ext4 size for Android:");
	for (i = 0; i < n; i++) {
		if (i == sel)
			con("\033[7m> %4d MiB%s\033[0m", size[i],
			    size[i] == def ? " (default)" : "");
		else
			con("  %4d MiB%s", size[i],
			    size[i] == def ? " (default)" : "");
	}
	con("More space = more apps.");
	con("The rest of the card stays FAT32.");
	con("UP/DOWN choose");
	con("A = use this size   B = default");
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

/* The checksum pass hashes android/system.img (192 MiB on CM6, 256 MiB on
 * CM7) on the 268 MHz ARM11, which is minutes on a real card and much longer
 * in the emulator.  Ask first; CYANO3DS/install-skip-verify still bypasses
 * the question for scripted bring-up. */
static int ask_verify(int timeout)
{
	double deadline = now_s() + timeout;

	con("");
	con("Cyano3DS installer");
	con("Check the card against SHA256SUMS?");
	con("A = check (recommended)");
	con("B = skip (faster, bring-up only)");
	con("Checking catches a corrupt copy or");
	con("a card mixed from two releases.");
	if (!nsrc)
		con("(no input device: check in %ds)", timeout);

	for (;;) {
		int key = next_key(deadline);

		if (!key) {
			con("no key: checking");
			printf("verify\n");
			fflush(stdout);
			return 0;
		}
		if (is_a(key)) {
			con("checking the card");
			printf("verify\n");
			fflush(stdout);
			return 0;
		}
		if (is_b(key)) {
			con("skipping the check");
			printf("skip\n");
			fflush(stdout);
			return 0;
		}
	}
}

/* The commit point.  Choosing a size and deciding whether to verify only set
 * up the run; this is the only prompt that changes the card, so it must be
 * possible to say no.  A/Enter installs, B/Esc cancels, and - because a
 * hands-off boot must not repartition the card by itself - a timeout cancels
 * as well.  CYANO3DS/install-yes lets automation skip this prompt. */
static int ask_install(int mib, int update, int timeout)
{
	double deadline = now_s() + timeout;

	con("");
	con("Cyano3DS installer");
	if (update) {
		con("Update Android on this card?");
		con("%d MiB ext4 partition: kept", mib);
		con("/system: refreshed");
		con("/data:   kept");
	} else {
		con("Install Android on this card?");
		con("The card gets a %d MiB ext4", mib);
		con("partition after the FAT32 one.");
		con("FAT files are not moved.");
	}
	con("A = install   B = cancel");
	if (!nsrc)
		con("(no input device: cancel in %ds)", timeout);

	for (;;) {
		int key = next_key(deadline);

		if (!key) {
			con("no key: cancelled, card unchanged");
			printf("cancel\n");
			fflush(stdout);
			return 0;
		}
		if (is_a(key)) {
			con("installing");
			printf("install\n");
			fflush(stdout);
			return 0;
		}
		if (is_b(key)) {
			con("cancelled, card unchanged");
			printf("cancel\n");
			fflush(stdout);
			return 0;
		}
	}
}

int main(int argc, char **argv)
{
	int size[MAXSIZES], n = 0, sel = 0, def = 0, def_ok = 0;
	int i, a, timeout = 30, ask = 0, ask_install_mib = 0, update = 0;
	double deadline;

	for (a = 1; a < argc; a++) {
		if (!strcmp(argv[a], "--ask-verify")) {
			ask = 1;
		} else if (!strcmp(argv[a], "--ask-install") && a + 1 < argc) {
			ask_install_mib = atoi(argv[++a]);
		} else if (!strcmp(argv[a], "--update")) {
			update = 1;
		} else if (!strcmp(argv[a], "--default") && a + 1 < argc) {
			def = atoi(argv[++a]);
		} else if (!strcmp(argv[a], "--timeout") && a + 1 < argc) {
			timeout = atoi(argv[++a]);
		} else {
			int v = atoi(argv[a]);

			if (v > 0 && n < MAXSIZES)
				size[n++] = v;
		}
	}
	if (!n && !ask && !ask_install_mib) {
		fprintf(stderr, "usage: install-menu [--default MIB] "
			"[--timeout SEC] MIB...\n"
			"       install-menu --ask-verify [--timeout SEC]\n"
			"       install-menu --ask-install MIB [--update] "
			"[--timeout SEC]\n");
		return 2;
	}
	if (timeout < 1)
		timeout = 1;

	tty = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	if (tty < 0)
		tty = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	quiet_echo(tty);
	open_devices();

	if (ask)
		return ask_verify(timeout);
	if (ask_install_mib)
		return ask_install(ask_install_mib, update, timeout);

	for (i = 0; i < n; i++) {
		if (size[i] == def) {
			sel = i;
			def_ok = 1;
		}
	}
	/* A default that is not offered (a release built without its own image)
	 * still has to produce a valid answer. */
	if (!def_ok)
		def = size[0];

	draw(size, n, sel, def);
	if (!nsrc)
		con("(no input device: default in %ds)", timeout);

	deadline = now_s() + timeout;
	for (;;) {
		int key = next_key(deadline);

		if (!key) {
			con("no key: using the default, %d MiB", def);
			printf("%d\n", def);
			fflush(stdout);
			return 0;
		}
		if (key == KEY_UP || key == KEY_LEFT) {
			sel = (sel + n - 1) % n;
			draw(size, n, sel, def);
		} else if (key == KEY_DOWN || key == KEY_RIGHT) {
			sel = (sel + 1) % n;
			draw(size, n, sel, def);
		} else if (is_a(key)) {
			con("selected %d MiB", size[sel]);
			printf("%d\n", size[sel]);
			fflush(stdout);
			return 0;
		} else if (is_b(key)) {
			con("selected the default, %d MiB", def);
			printf("%d\n", def);
			fflush(stdout);
			return 0;
		}
	}
}
