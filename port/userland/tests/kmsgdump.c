// SPDX-License-Identifier: GPL-2.0
/*
 * kmsgdump.c - stream the kernel log to a file, durable per message
 *
 * Replaces the initramfs' old "cat /dev/kmsg > file &" for one reason: a hard
 * hang (or an oops that wedges the machine) can happen milliseconds after the
 * interesting message, and with the plain cat the last messages sit in the page
 * cache and never reach the SD card.  That is exactly how the first Android
 * boot attempt lost the "exception" the console showed.
 *
 * This tool:
 *   - opens /dev/kmsg, seeks to the oldest record (so the whole boot log is
 *     captured, no separate dmesg snapshot needed),
 *   - drains everything available, writes it out, then fflush+fsync,
 *   - sleeps briefly and repeats.
 *
 * Reading /dev/kmsg consumes records for *this* reader only; the printk console
 * path is independent, so the top screen keeps showing everything too.
 *
 * An oops disables the world for seconds: on this port the console prints the
 * dump ~140 ms per line, so ~7 s pass between the first "Internal error:" line
 * and the final "Kernel panic".  Android sets panic_on_oops, so the machine
 * stops there and the periodic tmpfs->SD flusher (10 s) never runs again: the
 * panic was lost that way and only the photo of the *tail* of the
 * screen survived.  So when this reader sees an oops header it immediately
 * copies the tail of the log to the card, and repeats every 2 s for half a
 * minute: the header (PC/LR, the trace) is on the card by the time the panic
 * finishes printing.
 *
 * The reader blocks in poll() rather than sleeping: a panic can follow the
 * oops within milliseconds when the console is fast (the emulator), and
 * /dev/kmsg reports readable the moment a record lands, so this also stops
 * the tool from burning a CPU every 200 ms for the whole boot.
 *
 * Usage: kmsgdump <output-file> [oops-copy-file]
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <poll.h>

#define READ_CHUNK 8192
#define OOPS_TAIL (256 * 1024)

static const char *oops_path = "/mnt/sd/CYANO3DS/kmsg-oops.txt";

/* Copy the last OOPS_TAIL bytes of src to oops_path, fsynced. */
static void copy_oops_tail(const char *src)
{
	static char b[16384];
	off_t sz, start;
	ssize_t n;
	int in, out;

	in = open(src, O_RDONLY);
	if (in < 0)
		return;
	sz = lseek(in, 0, SEEK_END);
	start = sz > OOPS_TAIL ? sz - OOPS_TAIL : 0;
	lseek(in, start, SEEK_SET);
	out = open(oops_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	while (out >= 0 && (n = read(in, b, sizeof(b))) > 0) {
		ssize_t off = 0;

		while (off < n) {
			ssize_t w = write(out, b + off, n - off);

			if (w <= 0) {
				off = n;	/* give up, keep the console copy */
				break;
			}
			off += w;
		}
	}
	if (out >= 0) {
		fsync(out);
		close(out);
	}
	close(in);
}

/* The first line of an ARM oops, or of the panic that follows it. */
static int looks_like_oops(const char *s, size_t n)
{
	static const char *needles[] = {
		"Internal error:", "Kernel panic", "---[ end trace",
		"Unable to handle kernel", "Unhandled fault", "kernel BUG at",
	};
	size_t i;

	for (i = 0; i < sizeof(needles) / sizeof(needles[0]); i++)
		if (memmem(s, n, needles[i], strlen(needles[i])))
			return 1;
	return 0;
}

int main(int argc, char **argv)
{
	unsigned char buf[READ_CHUNK];
	const char *path = argc > 1 ? argv[1] : "/mnt/sd/CYANO3DS/kmsg.log";
	off_t dropped = 0;
	time_t oops_until = 0, next_copy = 0;
	int fd, out;

	if (argc > 2)
		oops_path = argv[2];

	fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		fprintf(stderr, "kmsgdump: cannot open /dev/kmsg: %s\n", strerror(errno));
		return 1;
	}
	/* 0 = oldest record still in the ring buffer */
	if (lseek(fd, 0, SEEK_SET) == (off_t)-1)
		fprintf(stderr, "kmsgdump: lseek(0) failed: %s\n", strerror(errno));

	out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out < 0) {
		fprintf(stderr, "kmsgdump: cannot open %s: %s\n", path, strerror(errno));
		return 1;
	}

	fprintf(stderr, "kmsgdump: streaming /dev/kmsg -> %s\n", path);

	for (;;) {
		int got = 0;
		ssize_t n;

		while ((n = read(fd, buf, sizeof(buf))) > 0) {
			ssize_t off = 0;

			if (!oops_until && looks_like_oops((char *)buf, n)) {
				fprintf(stderr, "kmsgdump: oops seen, copying the"
					" log tail to %s\n", oops_path);
				oops_until = time(NULL) + 30;
				next_copy = 0;
			}
			while (off < n) {
				ssize_t w = write(out, buf + off, n - off);

				if (w < 0) {
					if (errno == EINTR)
						continue;
					/* device full or gone: keep going, but say so */
					fprintf(stderr, "kmsgdump: write: %s\n",
						strerror(errno));
					break;
				}
				off += w;
			}
			got = 1;
		}
		if (n < 0 && errno == EPIPE)	/* ring buffer overrun indicator */
			dropped++;
		if (got) {
			fsync(out);		/* the whole point of this tool */
		}
		if (dropped && (dropped % 50) == 1)
			fprintf(stderr, "kmsgdump: %lld overruns so far\n",
				(long long)dropped);

		if (oops_until) {
			time_t now = time(NULL);

			if (now >= next_copy) {
				copy_oops_tail(path);
				next_copy = now + 2;
			}
			if (now > oops_until)
				oops_until = 0;
		}

		{
			struct pollfd pfd = { .fd = fd, .events = POLLIN };

			poll(&pfd, 1, 200);
		}
	}

	return 0;
}
