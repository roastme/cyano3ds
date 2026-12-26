// SPDX-License-Identifier: GPL-2.0
/*
 * kmsgdump.c - stream the kernel log to a file, durable per message
 *
 * A plain "cat /dev/kmsg > file &" loses the last messages in the page
 * cache if the machine hangs milliseconds later; they never reach the
 * SD card. This reader fsyncs per message.
 *
 * This tool:
 *   - opens /dev/kmsg, seeks to the oldest record on a fresh boot, or to
 *     the record after the last one consumed before a supervisor restart,
 *   - drains everything available, writes it out, then fflush+fsync,
 *   - sleeps briefly and repeats.
 *
 * Reading /dev/kmsg consumes records for *this* reader only; the printk console
 * path is independent, so the top screen keeps showing everything too.
 *
 * An oops disables the world for seconds: on this port the console prints the
 * dump ~140 ms per line, so ~7 s pass between the first "Internal error:" line
 * and the final "Kernel panic".  Android sets panic_on_oops, so the machine
 * stops there and the periodic tmpfs->SD flusher (10 s) never runs again.
 * So when this reader sees an oops header it immediately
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
#include <sys/stat.h>

#define READ_CHUNK 8192
#define OOPS_TAIL (256 * 1024)

static const char *oops_path = "/mnt/sd/CYANO3DS/kmsg-oops.txt";
static const char *seq_path = "/mnt/probe/kmsgdump.seq";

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
	while (out >= 0 && (n = read(in, b, sizeof(b))) != 0) {
		ssize_t off = 0;

		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			break;
		}
		while (off < n) {
			ssize_t w = write(out, b + off, n - off);

			if (w < 0) {
				if (errno == EINTR || errno == EAGAIN)
					continue;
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

static long long monotonic_sec(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
		return 0;
	return (long long)ts.tv_sec;
}

/* /dev/kmsg lines start with "PRIORITY,SEQNUM,TIMESTAMP,...". */
static long long line_seqno(const char *s, size_t n)
{
	const char *comma;
	char *end;

	comma = memchr(s, ',', n);
	if (!comma)
		return -1;
	strtoll(comma + 1, &end, 10);
	if (end == comma + 1 || *end != ',')
		return -1;
	return strtoll(comma + 1, NULL, 10);
}

/* Persist the last seen /dev/kmsg sequence number so a supervisor restart
 * (1 s gap) resumes with SEEK_SET and skips consumed records instead of
 * SEEK_END, which would drop everything emitted during the gap. */
static void save_last_seq(long long seq)
{
	char buf[32];
	int fd;

	snprintf(buf, sizeof(buf), "%lld\n", seq);
	fd = open(seq_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return;
	if (write(fd, buf, strlen(buf)) < 0)
		;
	close(fd);
}

static long long load_last_seq(void)
{
	char buf[32];
	ssize_t n;
	int fd = open(seq_path, O_RDONLY);
	long long seq = -1;

	if (fd < 0)
		return -1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	seq = strtoll(buf, NULL, 10);
	return seq >= 0 ? seq : -1;
}

int main(int argc, char **argv)
{
	unsigned char buf[READ_CHUNK];
	const char *path = argc > 1 ? argv[1] : "/mnt/sd/CYANO3DS/kmsg.log";
	off_t dropped = 0;
	long long oops_until = 0, next_copy = 0, last_status = 0;
	long long last_seq = load_last_seq();
	unsigned long long total_bytes = 0;
	int append = 0;
	int fd, out;

	if (argc > 2)
		oops_path = argv[2];

	fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		fprintf(stderr, "kmsgdump: cannot open /dev/kmsg: %s\n", strerror(errno));
		return 1;
	}
	/*
	 * If a previous kmsgdump left a non-empty log (supervisor restart),
	 * append and start at the *new* records instead of replaying the whole
	 * ring into a truncated file.  A fresh boot has no file yet, so seek
	 * to the oldest record and capture the complete boot log.  On restart
	 * seek to the start and skip records with seq <= last_seq: SEEK_END
	 * would drop any record emitted during the 1 s restart gap.
	 */
	{
		struct stat st;

		if (stat(path, &st) == 0 && st.st_size > 0)
			append = 1;
	}
	if (append && last_seq >= 0) {
		if (lseek(fd, 0, SEEK_SET) == (off_t)-1)
			fprintf(stderr, "kmsgdump: lseek(0) failed: %s\n", strerror(errno));
	} else if (lseek(fd, 0, append ? SEEK_END : SEEK_SET) == (off_t)-1) {
		fprintf(stderr, "kmsgdump: lseek(%s) failed: %s\n",
			append ? "end" : "0", strerror(errno));
	}

	out = open(path, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC),
		   0644);
	if (out < 0) {
		fprintf(stderr, "kmsgdump: cannot open %s: %s\n", path, strerror(errno));
		return 1;
	}

	fprintf(stderr, "kmsgdump: streaming /dev/kmsg -> %s%s%s\n", path,
		append ? " (append after restart)" : "",
		(append && last_seq >= 0) ? " (resume by seqno)" : "");
	last_status = monotonic_sec();

	for (;;) {
		int got = 0, seq_changed = 0;
		ssize_t n;

		while ((n = read(fd, buf, sizeof(buf))) > 0) {
			ssize_t off = 0;

			if (!oops_until && looks_like_oops((char *)buf, n)) {
				fprintf(stderr, "kmsgdump: oops seen, copying the"
					" log tail to %s\n", oops_path);
				oops_until = monotonic_sec() + 30;
				next_copy = 0;
			}
			while (off < n) {
				const char *line = (const char *)buf + off;
				const char *nl = memchr(line, '\n', n - off);
				size_t llen = nl ? (size_t)(nl - line + 1) : (size_t)(n - off);
				long long seq = line_seqno(line, llen);

				/* Always track the sequence number, so a fresh
				 * boot persists it for a later supervisor restart;
				 * only dedup when resuming an existing log. */
				if (append && last_seq >= 0 && seq >= 0 &&
				    seq <= last_seq) {
					off += (ssize_t)llen;
					continue;
				}
				if (seq >= 0) {
					last_seq = seq;
					seq_changed = 1;
				}
				{
					ssize_t w = write(out, line, llen);

					if (w < 0) {
						if (errno == EINTR || errno == EAGAIN)
							continue;
						/* device full or gone: keep going, but say so */
						fprintf(stderr, "kmsgdump: write: %s\n",
							strerror(errno));
						off = n;
						break;
					}
					off += w;
					total_bytes += (unsigned long long)w;
				}
			}
			got = 1;
		}
		if (n < 0 && errno == EPIPE)	/* ring buffer overrun indicator */
			dropped++;
		else if (n < 0 && errno != EINTR && errno != EAGAIN)
			fprintf(stderr, "kmsgdump: read: %s\n", strerror(errno));
		if (got) {
			fsync(out);		/* the whole point of this tool */
			if (seq_changed)
				save_last_seq(last_seq);
		}
		if (dropped && (dropped % 50) == 1)
			fprintf(stderr, "kmsgdump: %lld overruns so far\n",
				(long long)dropped);

		/*
		 * Periodic liveness line into the supervisor's stderr log, so a
		 * caller that finds kmsg.log stopped can tell "reader died" from
		 * "reader alive but no kernel messages" (or "reader wedged").
		 */
		{
			long long now = monotonic_sec();

			if (now - last_status >= 60) {
				last_status = now;
				fprintf(stderr,
					"kmsgdump: alive t=%lld bytes=%llu dropped=%lld\n",
					now, total_bytes, (long long)dropped);
			}
		}

		if (oops_until) {
			long long now = monotonic_sec();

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
