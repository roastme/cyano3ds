// SPDX-License-Identifier: GPL-2.0-only
/*
 * install-progress.c - progress reporting for the Cyano3DS SD-card installer
 *
 * The installer runs on one ARM11 core with the top screen as its console and
 * nothing else to look at, so every long step has to say what it is doing.
 * The console is a rotated fbcon (fbcon=rotate:1): about 30 columns per line,
 * so status lines are kept short and printed at most every 10 s (a bare CR
 * written to /dev/tty0 is not honoured here: every update became its own
 * line).  A heartbeat also goes to /dev/kmsg once a minute, which is what
 * survives in dmesg.
 *
 * Subcommands:
 *
 *   install-progress write [-f] DEV [LABEL [TOTAL]]
 *                                               stdin -> DEV, skipping zeros
 *                                               (-f: write every byte)
 *   install-progress size DIR                   sum of file sizes under DIR
 *   install-progress watch DIR [TOTAL] [LABEL]  report DIR's size every 5 s
 *   install-progress uptime                     seconds since boot
 *   install-progress countdown SECS              "powering off in N s" line
 *                                               (for `cp -a`, which cannot
 *                                               count what it has copied)
 *
 * `write` is the important one: the shipped ext4 image (512 MiB CM7,
 * 384 MiB CM6) is almost entirely zero (mkfs writes group 0; every other
 * block group is EXT4_BG_*_UNINIT, so ext4 regenerates the bitmaps instead of
 * reading them).  Writing the zeros costs minutes of SD card on the 3DS;
 * seeking past them costs nothing.  e2fsck and the kernel both accept the
 * result - set CYANO3DS/install-full-write on the card to write every byte
 * anyway.
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/fs.h>
#endif

#define CHUNK		(1u << 20)	/* 1 MiB: one SD card write burst */
#define TICK		10.0		/* console progress line, seconds */
#define KMSG_TICK	60.0		/* dmesg heartbeat, seconds */

static int tty = -1, kmsg = -1;

static double now_s(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void console_init(void)
{
	tty = open("/dev/tty0", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	if (tty < 0)
		tty = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	if (tty < 0)
		tty = 1;		/* host runs of this tool: see the output */
	kmsg = open("/dev/kmsg", O_WRONLY | O_NOCTTY);
}

/* One console line.  A bare CR is not honoured by this fbcon VT (every
 * update came out as a separate line), so whole lines are printed and the
 * callers throttle: a 20 minute step costs ~40 lines. */
static void status(const char *fmt, ...)
{
	char buf[160];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	buf[n++] = '\n';
	buf[n] = '\0';
	if (tty >= 0)
		(void)!write(tty, buf, (size_t)n);
}

/* Status line, finished: newline, and a copy in dmesg. */
static void note(const char *fmt, ...)
{
	char buf[200], kb[240];
	va_list ap;
	int n, m;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n > sizeof(buf) - 3)
		n = (int)(sizeof(buf) - 3);
	buf[n++] = '\n';
	buf[n] = '\0';
	if (tty >= 0)
		(void)!write(tty, buf, (size_t)n);
	m = snprintf(kb, sizeof(kb), "<6>install: %s", buf);
	if (m > 0 && kmsg >= 0) {
		if ((size_t)m > sizeof(kb) - 1)
			m = (int)(sizeof(kb) - 1);
		(void)!write(kmsg, kb, (size_t)m);
	}
}

static void mib(char *out, size_t len, double bytes)
{
	if (bytes >= 1024.0 * 1024.0)
		snprintf(out, len, "%.0fM", bytes / (1024.0 * 1024.0));
	else if (bytes >= 1024.0)
		snprintf(out, len, "%.0fK", bytes / 1024.0);
	else
		snprintf(out, len, "%.0fB", bytes);
}

/* "2m50s", "12s", "1h05m": kept to 3-4 characters of width where possible. */
static void fmt_eta(char *out, size_t len, double secs)
{
	int s;

	if (!(secs >= 0) || secs > 99.0 * 3600.0) {
		snprintf(out, len, "--");
		return;
	}
	s = (int)(secs + 0.5);
	if (s >= 3600)
		snprintf(out, len, "%dh%02dm", s / 3600, (s % 3600) / 60);
	else if (s >= 60)
		snprintf(out, len, "%dm%02ds", s / 60, s % 60);
	else
		snprintf(out, len, "%ds", s);
}

static int all_zero(const unsigned char *p, size_t n)
{
	size_t i;

	for (i = 0; i + 8 <= n; i += 8) {
		uint64_t v;

		memcpy(&v, p + i, 8);
		if (v)
			return 0;
	}
	for (; i < n; i++)
		if (p[i])
			return 0;
	return 1;
}

static ssize_t read_full(int fd, void *buf, size_t n)
{
	size_t got = 0;

	while (got < n) {
		ssize_t r = read(fd, (char *)buf + got, n - got);

		if (r < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (r == 0)
			break;
		got += (size_t)r;
	}
	return (ssize_t)got;
}

static int write_full(int fd, const void *buf, size_t n)
{
	size_t done = 0;

	while (done < n) {
		ssize_t w = write(fd, (const char *)buf + done, n - done);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		done += (size_t)w;
	}
	return 0;
}

/* -------------------------------------------------------------- write ---- */

static int cmd_write(int argc, char **argv)
{
	const char *dev, *label;
	int full = 0;
	unsigned char *buf;
	double t0, t, last, last_kmsg, prev_done, prev_t;
	double total, done, written, skipped;
	long long devsize;
	int is_blk = 0, fd, rc = 0;

	if (argc > 1 && (!strcmp(argv[1], "-f") || !strcmp(argv[1], "--full"))) {
		full = 1;
		argc--;
		argv++;
	}
	if (argc < 2) {
		fprintf(stderr, "usage: install-progress write [-f] DEV [LABEL [TOTAL]]\n");
		return 2;
	}
	dev = argv[1];
	label = argc > 2 ? argv[2] : "image";
	total = argc > 3 ? strtod(argv[3], NULL) : 0;

	fd = open(dev, O_WRONLY);
	if (fd < 0) {
		note("%s: cannot open %s: %s", label, dev, strerror(errno));
		return 1;
	}
	buf = malloc(CHUNK);
	if (!buf) {
		note("%s: out of memory", label);
		close(fd);
		return 1;
	}

	/* Never run off the end of a partition that is too small: that would
	 * overwrite whatever follows it. */
	devsize = lseek(fd, 0, SEEK_END);
	if (devsize < 0) {
#ifdef BLKGETSIZE64
		uint64_t bsz = 0;
		struct stat st;

		if (fstat(fd, &st) == 0 && S_ISBLK(st.st_mode))
			is_blk = 1;
		if (ioctl(fd, BLKGETSIZE64, &bsz) == 0)
			devsize = (long long)bsz;
#endif
	}
	if (devsize < 0) {
		note("%s: cannot determine size of %s: %s", label, dev,
		     strerror(errno));
		rc = 1;
		goto out;
	}
	if (lseek(fd, 0, SEEK_SET) < 0) {
		note("%s: cannot seek in %s: %s", label, dev, strerror(errno));
		rc = 1;
		goto out;
	}
	if (total > 0 && (devsize > 0 || is_blk) && devsize < (long long)total) {
		note("%s: %s holds %lld bytes, image needs %.0f", label, dev,
		     devsize, total);
		rc = 1;
		goto out;
	}

	t0 = prev_t = now_s();
	last = t0 - TICK;	/* one line as soon as data starts flowing */
	last_kmsg = t0;
	prev_done = 0;
	done = written = skipped = 0;

	for (;;) {
		ssize_t n = read_full(0, buf, CHUNK);
		int pct;

		t = now_s();
		if (n < 0) {
			note("%s: read error: %s", label, strerror(errno));
			rc = 1;
			goto out;
		}
		if (n == 0)
			break;

		if (!full && all_zero(buf, (size_t)n)) {
			if (lseek(fd, n, SEEK_CUR) < 0) {
				/* Not seekable (plain file?): write the zeros. */
				if (write_full(fd, buf, (size_t)n) < 0) {
					note("%s: write error: %s", label,
					     strerror(errno));
					rc = 1;
					goto out;
				}
				written += n;
			} else {
				skipped += n;
			}
		} else if (write_full(fd, buf, (size_t)n) < 0) {
			note("%s: write error: %s", label, strerror(errno));
			rc = 1;
			goto out;
		} else {
			written += n;
		}
		done += n;

		pct = total > 0 ? (int)(done * 100.0 / total) : -1;
		if (t - last >= TICK) {
			char a[16], b[16], r[16], e[16];
			double rate = (t > prev_t) ?
				(done - prev_done) / (t - prev_t) : 0;
			double avg = (t - t0) > 0 ? done / (t - t0) : 0;

			mib(a, sizeof(a), done);
			mib(b, sizeof(b), total);
			mib(r, sizeof(r), rate);
			fmt_eta(e, sizeof(e), (total > 0 && avg > 0) ?
				(total - done) / avg : -1);
			if (total > 0)
				status("%s %d%% %s/%s %s/s eta %s", label, pct, a,
				       b, r, e);
			else
				status("%s %s %s/s", label, a, r);
			last = t;
			prev_done = done;
			prev_t = t;
		}
		if (t - last_kmsg >= KMSG_TICK) {
			char a[16], b[16];
			double rate = (t > prev_t) ?
				(done - prev_done) / (t - prev_t) : 0;

			char e[16];
			double avg = (t - t0) > 0 ? done / (t - t0) : 0;

			last_kmsg = t;
			mib(a, sizeof(a), done);
			mib(b, sizeof(b), total);
			fmt_eta(e, sizeof(e), (total > 0 && avg > 0) ?
				(total - done) / avg : -1);
			note("%s: %s of %s at %.1f MB/s, %.0f s, eta %s", label, a,
			     b, rate / 1e6, t - t0, e);
		}
	}

	if (total > 0)
		status("%s 100%%", label);
	{
		char a[16], b[16];
		double dt = now_s() - t0;

		mib(a, sizeof(a), written);
		mib(b, sizeof(b), skipped);
		note("%s: %s written, %s skipped, %.0f s", label, a, b, dt);
	}
out:
	free(buf);
	close(fd);
	return rc;
}

/* --------------------------------------------------------------- size ---- */

static int walk_size(const char *dir, double *sum)
{
	DIR *d = opendir(dir);
	struct dirent *de;

	if (!d)
		return -1;
	while ((de = readdir(d))) {
		char path[512];
		struct stat st;

		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
		if (lstat(path, &st))
			continue;
		if (S_ISDIR(st.st_mode)) {
			walk_size(path, sum);
		} else if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) {
			*sum += (double)st.st_size;
		}
	}
	closedir(d);
	return 0;
}

static int cmd_size(int argc, char **argv)
{
	double sum = 0;

	if (argc < 2)
		return 2;
	if (walk_size(argv[1], &sum))
		return 1;
	printf("%.0f\n", sum);
	return 0;
}

/* ----------------------------------------------------------- countdown ---- */

static int cmd_countdown(int argc, char **argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 0;

	if (n <= 0)
		status("powering off");
	else
		status("powering off in %d s", n);
	return 0;
}

/* ------------------------------------------------------------- uptime ---- */

static int cmd_uptime(int argc, char **argv)
{
	FILE *f = fopen("/proc/uptime", "r");
	double up = 0;

	(void)argc;
	(void)argv;
	if (f) {
		if (fscanf(f, "%lf", &up) != 1)
			up = 0;
		fclose(f);
	}
	printf("%.0f\n", up);
	return 0;
}

/* -------------------------------------------------------------- watch ---- */

static volatile sig_atomic_t stop;

static void on_term(int sig)
{
	(void)sig;
	stop = 1;
}

static int cmd_watch(int argc, char **argv)
{
	const char *dir, *label;
	double total = 0, t_start;

	if (argc < 2) {
		fprintf(stderr,
			"usage: install-progress watch DIR [TOTAL [LABEL]]\n");
		return 2;
	}
	dir = argv[1];
	total = argc > 2 ? strtod(argv[2], NULL) : 0;
	label = argc > 3 ? argv[3] : "copy";

	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);

	t_start = now_s();
	while (!stop) {
		double sum = 0, t0, avg;
		char a[16], b[16], e[16];

		walk_size(dir, &sum);
		mib(a, sizeof(a), sum);
		mib(b, sizeof(b), total);
		avg = (t0 = now_s()) > t_start ?
			sum / (t0 - t_start) : 0;
		fmt_eta(e, sizeof(e), (total > 0 && avg > 0) ?
			(total - sum) / avg : -1);
		if (total > 0)
			status("%s %d%% %s/%s eta %s", label,
			       (int)(sum * 100.0 / total), a, b, e);
		else
			status("%s %s", label, a);
		while (!stop && now_s() - t0 < 10.0)
			usleep(200000);
	}
	return 0;
}

int main(int argc, char **argv)
{
	console_init();
	if (argc < 2) {
		fprintf(stderr,
			"usage: install-progress {write|size|watch} ...\n");
		return 2;
	}
	if (!strcmp(argv[1], "write"))
		return cmd_write(argc - 1, argv + 1);
	if (!strcmp(argv[1], "size"))
		return cmd_size(argc - 1, argv + 1);
	if (!strcmp(argv[1], "watch"))
		return cmd_watch(argc - 1, argv + 1);
	if (!strcmp(argv[1], "uptime"))
		return cmd_uptime(argc - 1, argv + 1);
	if (!strcmp(argv[1], "countdown"))
		return cmd_countdown(argc - 1, argv + 1);
	fprintf(stderr, "install-progress: unknown subcommand %s\n", argv[1]);
	return 2;
}
