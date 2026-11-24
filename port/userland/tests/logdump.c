// SPDX-License-Identifier: GPL-2.0
/*
 * logdump.c - print Android logger entries as text
 *
 * The port's own reader for /dev/log/main and /dev/log/radio.  The stock logcat
 * would work too, but it needs a full /system to be mounted, needs the ioctl
 * set to behave, and lives on the card; this tool is static, lives in the
 * initramfs, and is started *before* Android's init runs, so the very first
 * Android messages are captured even if Android itself dies immediately.
 *
 * Entry format (see the kernel's drivers/staging/android/logger.c):
 *
 *   struct logger_entry { u16 len; u16 __pad; s32 pid; s32 tid;
 *                         s32 sec; s32 nsec; char msg[]; }
 *
 * where msg[] is  [priority][tag NUL][text].
 *
 * This tool is the *only* reader the bring-up init starts.  The kernel logger
 * in this port keeps one read position per device, not per open file (reading
 * consumes the entry, for every reader), so a second reader - the top-screen
 * `logcat` mirror used to be one - takes entries away from this one and the
 * SD card log ends up with a random half of the boot.  With `-c LEVEL` the
 * console mirror is a tee of this stream instead: warnings and errors go to
 * /dev/tty0 while everything is still written to stdout.
 *
 * Usage: logdump [-c LEVEL] [-t TTY] [device ...]
 *          -c LEVEL  also write entries of LEVEL and above to a console
 *                    (V D I W E F; default off)
 *          -t TTY    console device for -c (default /dev/tty0)
 *        (default devices: /dev/log/main /dev/log/radio)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/select.h>

#define ENTRY_HDR 20
#define MAX_ENTRY (4096 + 64)

#define LOG_UNKNOWN	0
#define LOG_VERBOSE	2
#define LOG_FATAL	7

static int con_fd = -1;
static int con_level = LOG_FATAL + 1;	/* off unless -c */

/* Index i holds the letter for level i + 1 (V=2 … F=7). */
static const char LEVELS[] = "?VDIWEF";

/* liblog writes the priority as a raw byte (ANDROID_LOG_*), some writers send
 * an ASCII digit.  Return the numeric level, or LOG_UNKNOWN. */
static int prio_level(unsigned char p)
{
	if (p >= '2' && p <= '7')
		return p - '0';
	if (p >= LOG_VERBOSE && p <= LOG_FATAL)
		return p;
	return LOG_UNKNOWN;
}

static char prio_letter(int lvl)
{
	return (lvl >= LOG_VERBOSE && lvl <= LOG_FATAL) ? "VDIWEF"[lvl - 2] : '?';
}

static void emit(const char *line, int lvl)
{
	fputs(line, stdout);
	fputc('\n', stdout);
	fflush(stdout);
	if (con_fd >= 0 && lvl >= con_level) {
		size_t n = strlen(line);

		if (write(con_fd, line, n) < 0 || write(con_fd, "\n", 1) < 0)
			; /* a dead console must not stop the SD log */
	}
}

static int dump_dev(const char *dev)
{
	unsigned char buf[MAX_ENTRY];
	char line[MAX_ENTRY + 64];
	int since_sync = 0;
	int fd = open(dev, O_RDONLY);

	if (fd < 0) {
		fprintf(stderr, "logdump: cannot open %s: %s\n", dev, strerror(errno));
		return -1;
	}
	fprintf(stderr, "logdump: reading %s\n", dev);

	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		struct tm tm;
		time_t t;
		unsigned char *m;

		if (n < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "logdump: read %s: %s\n", dev, strerror(errno));
			return -1;
		}
		if (n < ENTRY_HDR + 2)
			continue;

		{
			unsigned short len;
			int sec, pid;

			memcpy(&len, buf, 2);
			/* sec is at offset 12: len(2)+pad(2)+pid(4)+tid(4) */
			memcpy(&sec, buf + 12, 4);
			memcpy(&pid, buf + 4, 4);
			if (len == 0 || ENTRY_HDR + len > (size_t)n)
				continue;

			t = sec;
			localtime_r(&t, &tm);
			m = buf + ENTRY_HDR;

			/* payload = [priority][tag NUL][text]; render the tag
			 * separately so the pid and priority are visible.  The
			 * first version printed the payload verbatim and the
			 * (then-buggy) kernel had already eaten the head of every
			 * line, which hid which process logged what. */
			{
				unsigned int i, taglen = 0, used;
				int lvl = prio_level(m[0]);

				while (1 + taglen < len && m[1 + taglen] != 0)
					taglen++;
				used = snprintf(line, sizeof(line),
						"%02d:%02d:%02d %5d %c %.*s: ",
						tm.tm_hour, tm.tm_min, tm.tm_sec,
						pid, prio_letter(lvl),
						(int)taglen, m + 1);
				for (i = 1 + taglen + 1; i < len; i++) {
					unsigned char c = m[i];

					if (c == 0)
						continue;
					if (c < 0x20 || c > 0x7e)
						c = '.';
					if (used + 2 < sizeof(line))
						line[used++] = c;
				}
				line[used] = 0;
			}
			emit(line, prio_level(m[0]));
			/* make it durable too: an Android crash right after the last
			 * message must still be readable from the SD card */
			if (++since_sync >= 16) {
				since_sync = 0;
				fsync(fileno(stdout));
			}
		}
	}
}

static void usage(void)
{
	fprintf(stderr, "usage: logdump [-c LEVEL] [-t TTY] [device ...]\n");
	exit(2);
}

int main(int argc, char **argv)
{
	const char *tty = "/dev/tty0";
	int i, ndev = 0;
	char *devs[8];

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-c")) {
			const char *p;
			char c;

			if (++i >= argc)
				usage();
			c = argv[i][0];
			if (c >= 'a' && c <= 'z')
				c -= 32;
			p = strchr(LEVELS, c);
			if (!p || c == '?') {
				fprintf(stderr, "logdump: bad level '%s'\n", argv[i]);
				usage();
			}
			con_level = (int)(p - LEVELS) + 1;
		} else if (!strcmp(argv[i], "-t")) {
			if (++i >= argc)
				usage();
			tty = argv[i];
		} else if (ndev < (int)(sizeof(devs) / sizeof(devs[0]))) {
			devs[ndev++] = argv[i];
		} else {
			usage();
		}
	}

	if (con_level <= LOG_FATAL) {
		con_fd = open(tty, O_WRONLY | O_NONBLOCK);
		if (con_fd < 0)
			fprintf(stderr, "logdump: console mirror disabled (%s: %s)\n",
				tty, strerror(errno));
	}

	if (ndev) {
		for (i = 0; i < ndev; i++)
			dump_dev(devs[i]);
		return 0;
	}

	/* One process per device; the main log is the interesting one. */
	dump_dev("/dev/log/main");
	dump_dev("/dev/log/radio");
	return 0;
}
