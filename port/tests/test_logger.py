#!/usr/bin/env python3
"""Android logger ring buffer: host harness compiling the real logger.c logic.

Extracts the ring definitions and functions (logger_ring_realloc,
logger_ring_check, logger_read_len, logger_drop_oldest, logger_write_iter,
logger_read, logger_poll, logger_ioctl) from
port/kernel/drivers/staging/android/logger.c, provides minimal kernel shims,
and drives them through a command protocol from Python.  Checks basic FIFO
behaviour, both wrap paths, non-wrap overwrite, LOGGER_GET_LOG_LEN (including
underflow when empty), header integrity, and a 3500-operation fuzz test
against an independent ring model.  Also checks copy_to_user() failure
leaving head intact, LOGGER_GET_NEXT_ENTRY_LEN across a wrap boundary,
and wrap-preservation of newer entries in [0 .. old_tail).
"""
import random
import subprocess
import struct
import tempfile

from t3ds import *

SRC = PORT / "kernel/drivers/staging/android/logger.c"

if not have("gcc"):
    skip("no host gcc for logger harness")

src = read(SRC)


def slice_between(begin, end):
    i = src.index(begin)
    j = src.index(end, i)
    return src[i:j]


ring_defs = slice_between("#define LOGGER_ENTRY_MAX_LEN",
                          "/*\n * ARM9 black-box capture:")
ring_code = slice_between("static struct logger_log *file_to_log",
                          "static int logger_open(")

SHIM = r"""
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t __u16;
typedef int32_t __s32;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
typedef int64_t loff_t;
typedef long ssize_t;
typedef unsigned int __poll_t;
typedef long long ktime_t;
typedef int wait_queue_head_t;
typedef struct poll_table_struct poll_table;
struct poll_table_struct { int unused; };
struct miscdevice { int minor; };
struct mutex { int locked; };
struct file { void *private_data; int f_flags; };
struct kiocb { struct file *ki_filp; };
struct iov_iter { const u8 *src; size_t count; };
struct task_struct { int pid; };
static struct task_struct host_task;
#define current (&host_task)
#define PAGE_SIZE 4096
#define GFP_KERNEL 0
#define min(a, b) ((a) < (b) ? (a) : (b))
#define unlikely(x) (x)
#define _IO(c, n) ((unsigned int)(((c) << 16) | (n)))
#define EPOLLIN 0x001
#define EPOLLRDNORM 0x040
#define EPOLLOUT 0x004
#define EPOLLWRNORM 0x100
#define __packed __attribute__((packed))
#define ERESTARTSYS 512
#define __user
#define pr_err_ratelimited(fmt, ...) do { } while (0)

/* vmalloc emulation: page-aligned, tracked so is_vmalloc_addr() is truthful. */
#define MAX_VMA 64
static void *vma_list[MAX_VMA];
static int vma_count;
static void *zalloc_page_aligned(size_t size)
{
	void *p = NULL;
	if (posix_memalign(&p, PAGE_SIZE, size))
		return NULL;
	memset(p, 0, size);
	if (vma_count < MAX_VMA)
		vma_list[vma_count++] = p;
	return p;
}
static void *vzalloc(size_t size) { return zalloc_page_aligned(size); }
static bool is_vmalloc_addr(const void *p)
{
	int i;
	for (i = 0; i < vma_count; i++)
		if (vma_list[i] == p)
			return true;
	return false;
}
static void *kmalloc(size_t size, int flags) { (void)flags; return malloc(size); }
static void kfree(void *p) { free(p); }

static void mutex_init(struct mutex *m) { m->locked = 0; }
static void mutex_lock(struct mutex *m) { m->locked++; }
static void mutex_unlock(struct mutex *m) { m->locked--; }
static int mutex_lock_interruptible(struct mutex *m) { mutex_lock(m); return 0; }
static void init_waitqueue_head(wait_queue_head_t *q) { *q = 0; }
static void wake_up_interruptible(wait_queue_head_t *q) { (void)q; }
#define wait_event_interruptible(q, cond) (-EAGAIN)
static void poll_wait(struct file *f, wait_queue_head_t *q, poll_table *pt)
{ (void)f; (void)q; (void)pt; }

static int copy_from_kernel_nofault(void *dst, const void *src, size_t n)
{ memcpy(dst, src, n); return 0; }
static int copy_to_kernel_nofault(void *dst, const void *src, size_t n)
{ memcpy(dst, src, n); return 0; }
static size_t iov_iter_count(const struct iov_iter *i) { return i->count; }
static size_t copy_from_iter(void *dst, size_t n, struct iov_iter *i)
{
	size_t k = n < i->count ? n : i->count;
	memcpy(dst, i->src, k);
	i->src += k;
	i->count -= k;
	return k;
}
static bool host_fail_user_copy;
static int host_copy_to_user(void *dst, const void *src, size_t n)
{ if (host_fail_user_copy) return 1; memcpy(dst, src, n); return 0; }
#define copy_to_user host_copy_to_user
#define put_user(val, ptr) (*(ptr) = (val), 0)
static ktime_t ktime_get_real(void) { return 0; }
static struct timespec64 { long tv_sec; long tv_nsec; } ktime_to_timespec64(ktime_t t)
{ struct timespec64 ts = { 0, 0 }; (void)t; return ts; }
static int task_tgid_nr(struct task_struct *t) { (void)t; return 1; }
static int task_pid_nr(struct task_struct *t) { (void)t; return 1; }
/* glibc's sys/user.h defines copy_to_user() as a macro with reversed args;
 * keep the shim named host_copy_to_user and map it only in logger.c. */
void ctr_cap_log_append(const u8 *payload, size_t len) { (void)payload; (void)len; }

"""

DRIVER = r"""
/* Walk every header in the unread region, checking exact record framing. */
static int verify_ring(void)
{
	size_t limit = host_log.tail < host_log.head ? host_log.end : host_log.tail;
	size_t pos = host_log.head;
	int count = 0;

	while (pos != limit) {
		u32 len;
		size_t rec;
		if (limit < pos || pos + sizeof(len) > limit ||
		    copy_from_kernel_nofault(&len, host_log.buffer + pos, sizeof(len)) ||
		    len == 0 || len > LOGGER_ENTRY_MAX_LEN)
			return -1;
		rec = sizeof(len) + len;
		if (pos + rec > limit)
			return -1;
		pos += rec;
		count++;
	}
	if (host_log.tail < host_log.head) {
		pos = 0;
		limit = host_log.tail;
		while (pos != limit) {
			u32 len;
			size_t rec;
			if (limit < pos || pos + sizeof(len) > limit ||
			    copy_from_kernel_nofault(&len, host_log.buffer + pos, sizeof(len)) ||
			    len == 0 || len > LOGGER_ENTRY_MAX_LEN)
				return -1;
			rec = sizeof(len) + len;
			if (pos + rec > limit)
				return -1;
			pos += rec;
			count++;
		}
	}
	return count;
}

static int hexval(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static void print_hex(const u8 *p, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		printf("%02x", p[i]);
}

int main(void)
{
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;

	memset(&host_log, 0, sizeof(host_log));
	host_log.name = "test";
	host_file.private_data = &host_log;
	host_kiocb.ki_filp = &host_file;
	if (!logger_ring_realloc(&host_log))
		return 2;

	while ((n = getline(&line, &cap, stdin)) >= 0) {
		char *cmd = strtok(line, " \n");
		char *arg = strtok(NULL, " \n");
		if (!cmd)
			continue;
		if (!strcmp(cmd, "Q"))
			break;
		if (!strcmp(cmd, "W") && arg) {
			size_t len = strlen(arg) / 2, i;
			u8 *payload = malloc(len ? len : 1);
			struct iov_iter it;
			ssize_t ret;
			for (i = 0; i < len; i++) {
				int hi = hexval(arg[2 * i]), lo = hexval(arg[2 * i + 1]);
				if (hi < 0 || lo < 0) return 3;
				payload[i] = (u8)((hi << 4) | lo);
			}
			it.src = payload;
			it.count = len;
			ret = logger_write_iter(&host_kiocb, &it);
			printf("W %zd\n", ret);
			free(payload);
		} else if (!strcmp(cmd, "R") && arg) {
			size_t want = (size_t)strtoul(arg, NULL, 10);
			ssize_t ret;
			if (want > sizeof(host_out))
				want = sizeof(host_out);
			host_fail_user_copy = false;
			ret = logger_read(&host_file, host_out, want, NULL);
			if (ret > 0) {
				printf("R %zd ", ret);
				print_hex((const u8 *)host_out, (size_t)ret);
				printf("\n");
			} else {
				printf("R %zd\n", ret);
			}
		} else if (!strcmp(cmd, "E") && arg) {
			/* Force copy_to_user() to fail, then restore it. */
			size_t want = (size_t)strtoul(arg, NULL, 10);
			ssize_t ret;
			if (want > sizeof(host_out))
				want = sizeof(host_out);
			host_fail_user_copy = true;
			ret = logger_read(&host_file, host_out, want, NULL);
			host_fail_user_copy = false;
			printf("E %zd\n", ret);
		} else if (!strcmp(cmd, "L")) {
			u32 v = 0xdeadbeef;
			long ret = logger_ioctl(&host_file, LOGGER_GET_LOG_LEN, (unsigned long)&v);
			printf("L %ld %u\n", ret, v);
		} else if (!strcmp(cmd, "N")) {
			u32 v = 0xdeadbeef;
			long ret = logger_ioctl(&host_file, LOGGER_GET_NEXT_ENTRY_LEN, (unsigned long)&v);
			printf("N %ld %u\n", ret, v);
		} else if (!strcmp(cmd, "F")) {
			printf("F %ld\n", logger_ioctl(&host_file, LOGGER_FLUSH_LOG, 0));
		} else if (!strcmp(cmd, "S")) {
			printf("S %zu %zu %zu %zu\n", host_log.head, host_log.tail,
			       host_log.end, host_log.size);
		} else if (!strcmp(cmd, "V")) {
			printf("V %d\n", verify_ring());
		} else {
			return 4;
		}
		fflush(stdout);
	}
	free(line);
	return 0;
}
"""


HOST_DEFS = (
    "static struct logger_log host_log;\n"
    "static struct file host_file = { .f_flags = O_NONBLOCK };\n"
    "static struct kiocb host_kiocb;\n"
    "static char host_out[LOGGER_ENTRY_MAX_LEN + 64];\n"
)

class RingModel:
    """Independent FIFO model of the ring's eviction and watermark rules."""

    SIZE = 65536
    HDR = 20  # sizeof(struct logger_entry)
    MAX_PAYLOAD = 4096 - HDR  # LOGGER_ENTRY_MAX_LEN - sizeof(struct logger_entry)

    def entry_size(self, payload):
        return 4 + self.HDR + len(payload)

    def __init__(self):
        self.head = self.tail = self.end = 0
        self.records = []  # [(physical_offset, stored_payload)] in FIFO order

    def _clear(self):
        self.head = self.tail = self.end = 0
        self.records = []

    def _drop_oldest(self):
        off, payload = self.records.pop(0)
        check(off == self.head, f"model: drop at {off}, head {self.head}")
        self.head += self.entry_size(payload)
        if self.tail < self.head and self.head >= self.end:
            self.head = 0
            self.end = 0
        if self.head == self.tail:
            self._clear()

    def write(self, payload):
        stored = payload[:self.MAX_PAYLOAD]
        entry_sz = self.entry_size(stored)
        if entry_sz >= self.SIZE:
            return -22
        if self.tail + entry_sz >= self.SIZE:
            old_tail = self.tail
            if self.head == self.tail:
                # Empty ring near the end: discard stale region and start at 0.
                self._clear()
            elif self.tail < self.head:
                # Already wrapped: discard the remaining upper [head .. end)
                # records, then trim lower [0 .. old_tail) entries from 0
                # while their headers are readable, so newer entries in
                # [entry_sz .. old_tail) survive.
                while self.head < self.end and self.records:
                    off, p = self.records.pop(0)
                    check(off == self.head, f"model: upper wrap drop at {off}, head {self.head}")
                    self.head += self.entry_size(p)
                check(self.head >= self.end, "model: bad upper wrap framing")
                self.head = 0
                self.end = 0
                while self.head < old_tail and self.head <= entry_sz and self.records:
                    off, p = self.records.pop(0)
                    check(off == self.head, f"model: lower wrap drop at {off}, head {self.head}")
                    self.head += self.entry_size(p)
                if self.head >= old_tail:
                    self._clear()
                else:
                    self.end = old_tail
                    self.tail = 0
            else:
                while self.head < old_tail and self.head <= entry_sz:
                    if not self.records:
                        break
                    off, p = self.records[0]
                    check(off == self.head, f"model: wrap drop at {off}, head {self.head}")
                    self.records.pop(0)
                    self.head += self.entry_size(p)
                if self.head >= old_tail:
                    self._clear()
                else:
                    self.end = old_tail
                    self.tail = 0
        elif self.tail < self.head:
            while (self.head != self.tail and self.tail < self.head and
                   self.tail + entry_sz >= self.head):
                self._drop_oldest()
        check(self.tail + entry_sz <= self.SIZE, "model: write does not fit")
        self.records.append((self.tail, stored))
        self.tail += entry_sz
        return len(payload)

    def read(self):
        if self.head == self.tail:
            return None
        if self.tail < self.head and self.head >= self.end:
            self.head = 0
            self.end = 0
        off, payload = self.records.pop(0)
        check(off == self.head, f"model: read at {off}, head {self.head}")
        self.head += self.entry_size(payload)
        if self.tail < self.head and self.head >= self.end:
            self.head = 0
            self.end = 0
        if self.head == self.tail:
            self._clear()
        return payload

    def log_len(self):
        return sum(self.entry_size(p) for _, p in self.records)

    def flush(self):
        self._clear()


class Harness:
    def __init__(self, exe):
        self.proc = subprocess.Popen([str(exe)], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, text=True,
                                     bufsize=1)
        self.model = RingModel()

    def cmd(self, s):
        self.proc.stdin.write(s + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        check(bool(line), f"logger harness exited unexpectedly after cmd {s[:80]}")
        return line.strip().split()

    def state(self):
        parts = self.cmd("S")
        check(parts[0] == "S", f"bad S reply: {parts}")
        st = tuple(int(x) for x in parts[1:])
        m = self.model
        check(st == (m.head, m.tail, m.end, m.SIZE),
              f"ring state {st} != model {(m.head, m.tail, m.end, m.SIZE)}")
        check(st[0] < st[3] and st[1] < st[3] and st[2] <= st[3],
              f"indices out of range: {st}")
        if st[1] < st[0]:
            check(st[0] <= st[2], f"head > end with tail < head: {st}")
        return st

    def verify(self):
        r = self.cmd("V")
        check(r == ["V", str(len(self.model.records))],
              f"ring header verification: {r}, expected {len(self.model.records)}")

    def log_len(self):
        r = self.cmd("L")
        check(r[0] == "L" and r[1] == "0", f"LOGGER_GET_LOG_LEN failed: {r}")
        got = int(r[2])
        check(got == self.model.log_len(),
              f"LOGGER_GET_LOG_LEN {got} != expected {self.model.log_len()}")
        return got

    def next_len(self):
        r = self.cmd("N")
        if self.model.records:
            want = self.model.HDR + len(self.model.records[0][1])
        else:
            want = 0
        check(r == ["N", "0", str(want)],
              f"LOGGER_GET_NEXT_ENTRY_LEN {r} != expected {want}")
        return want

    def write(self, payload):
        r = self.cmd("W " + payload.hex())
        want = self.model.write(payload)
        check(r == ["W", str(want)], f"write returned {r}, expected {want}")
        self.state()
        self.verify()
        self.log_len()
        return want

    def read(self, cap=8192):
        if not self.model.records:
            r = self.cmd(f"R {cap}")
            check(r == ["R", "-11"], f"read on empty ring returned {r}, want -11")
            return None
        want = self.model.records[0][1]
        want_reclen = self.model.HDR + len(want)
        if cap < want_reclen:
            r = self.cmd(f"R {cap}")
            check(r == ["R", "-22"], f"short read returned {r}, want -22")
            self.state()
            self.verify()
            return None
        self.model.read()
        r = self.cmd(f"R {cap}")
        check(r[0] == "R" and r[1] == str(want_reclen),
              f"read length mismatch: got {r[1]} bytes, want {want_reclen}")
        raw = bytes.fromhex(r[2])
        check(struct.unpack_from("<HH", raw, 0) == (len(want), 0) and
              raw[self.model.HDR:] == want,
              f"read header/payload mismatch: header {raw[:4].hex()}")
        self.state()
        self.verify()
        self.log_len()
        return want

    def read_fault(self, cap=8192):
        """Force copy_to_user() to fail: -EFAULT with the ring unchanged."""
        before = self.state()
        r = self.cmd(f"E {cap}")
        check(r == ["E", "-14"], f"faulted read returned {r}, want -14")
        check(self.state() == before, "faulted read advanced head")
        self.verify()
        self.log_len()
        self.next_len()

    def flush(self):
        r = self.cmd("F")
        check(r == ["F", "0"], f"flush failed: {r}")
        self.model.flush()
        self.state()
        self.verify()
        self.log_len()

    def close(self):
        self.proc.stdin.write("Q\n")
        self.proc.stdin.flush()
        self.proc.stdin.close()
        check(self.proc.wait(timeout=10) == 0, "harness did not exit cleanly")


def payload(n, seed):
    """Deterministic pseudo-random payload of exactly n bytes."""
    rng = random.Random(seed)
    return bytes(rng.randrange(256) for _ in range(n))


with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    cfile = td / "logger_harness.c"
    # Append host globals after the extracted definitions (before functions).
    cfile.write_text(SHIM + "\n#line 1 \"logger.c:defs\"\n" + ring_defs +
                     "\n" + HOST_DEFS +
                     "\n#line 1 \"logger.c:ring\"\n" + ring_code +
                     "\n#line 1 \"harness.c\"\n" + DRIVER)
    exe = td / "logger_harness"
    r = run(["gcc", "-O1", "-Wall", "-Wextra", "-Wno-unused-function",
             "-Wno-unused-parameter", "-Wno-sign-compare",
             "-o", str(exe), str(cfile)])
    check(r.returncode == 0, "logger harness does not build: " + r.stderr[:1500])
    if r.returncode != 0:
        done()

    h = Harness(exe)

    # 1. Basic FIFO write/read, including GET_LOG_LEN and flush.
    writes = [payload(1 + i * 7, 100 + i) for i in range(12)]
    for i, p in enumerate(writes):
        h.write(p)
        h.next_len()
    check(h.log_len() == sum(4 + 20 + len(p) for p in writes),
          "LOGGER_GET_LOG_LEN wrong before wrap")
    for p in writes:
        check(h.read() == p, "basic FIFO order lost")
    h.state()
    check(h.log_len() == 0, "LOGGER_GET_LOG_LEN did not return 0 when empty")
    h.next_len()
    h.read()  # -EAGAIN
    h.flush()

    # 2. Wrap with head == 0: fill without reading, then force a wrap.
    fill = [payload(1500 + 13 * i, 200 + i) for i in range(40)]
    for p in fill:
        h.write(p)
    st = h.state()
    check(st[1] < st[0] and st[2] > st[0],
          f"expected wrapped state (tail < head < end), got {st}")
    h.next_len()
    expected = [p for _, p in h.model.records]
    check(len(expected) > 1, "wrap evicted too many entries")
    for p in expected:
        check(h.read() == p, "FIFO order broken across wrap (head == 0)")
    check(h.model.records == [], "unread entries left after wrap drain")
    h.log_len()
    h.flush()

    # 3. Wrap with head > 0: consume a few entries first so head is mid-buffer.
    pre = [payload(900 + 11 * i, 300 + i) for i in range(50)]
    for p in pre:
        h.write(p)
    for _ in range(5):
        h.read()
    st = h.state()
    check(st[0] > 0, f"expected head > 0 before wrap, got {st}")
    while not (h.model.tail < h.model.head):
        h.write(payload(1000 + (len(h.model.records) % 17) * 13, 400 + st[0]))
    st = h.state()
    check(st[1] < st[0] and st[2] > st[0],
          f"expected wrapped state with head > 0 before wrap, got {st}")
    expected = [p for _, p in h.model.records]
    for p in expected:
        check(h.read() == p, "FIFO order broken across wrap (head > 0)")
    h.log_len()
    h.flush()

    # 4. Non-wrap overwrite with tail < head: reach a wrapped state, advance
    #    head into [head, end), then write enough to overlap head.
    for p in [payload(1200 + 7 * i, 500 + i) for i in range(50)]:
        h.write(p)
    while not (h.model.tail < h.model.head):
        h.write(payload(1300, 600))
    h.read()
    h.read()
    st = h.state()
    check(st[1] < st[0], f"expected tail < head, got {st}")
    before = len(h.model.records)
    for i in range(6):
        h.write(payload(1600 + 3 * i, 700 + i))
    check(len(h.model.records) >= 1, "non-wrap overwrite dropped everything")
    check(len(h.model.records) <= before + 6,
          "non-wrap overwrite failed to evict oldest")
    expected = [p for _, p in h.model.records]
    for p in expected:
        check(h.read() == p, "FIFO order broken by non-wrap overwrite")
    h.log_len()
    h.flush()

    # 4b. Filling close to 64 KiB and draining the last entry must reset
    #     head/tail/end cleanly to 0; writes after that start at offset 0.
    while h.model.tail + 4 + h.model.HDR + 900 < h.model.SIZE:
        h.write(payload(900, 780 + h.model.tail))
    check(h.model.tail > 60000, f"failed to fill near buffer end: {h.model.tail}")
    while h.model.records:
        h.read()
    st = h.state()
    check(st == (0, 0, 0, h.model.SIZE),
          f"draining near end did not reset ring cleanly: {st}")
    p_empty = payload(900, 799)
    h.write(p_empty)
    check(h.state() == (0, 4 + h.model.HDR + len(p_empty), 0, h.model.SIZE),
          "write after near-end drain did not start at offset 0")
    check(h.read() == p_empty, "write after near-end drain lost the entry")
    check(h.log_len() == 0, "log len non-zero after drain")
    h.flush()

    # 5. LOGGER_GET_LOG_LEN across all phases (before wrap, after wrap, empty).
    h.write(payload(700, 800))
    h.write(payload(900, 801))
    h.log_len()
    h.read()
    h.log_len()
    while h.model.tail >= h.model.head:
        h.write(payload(1100, 802))
    h.log_len()
    check(h.log_len() > 0, "log len reported 0 on a wrapped non-empty ring")
    while h.model.records:
        h.read()
    check(h.log_len() == 0, "log len underflowed on empty ring")
    h.flush()
    check(h.log_len() == 0, "log len non-zero after flush")

    # 5b. copy_to_user() failure returns -EFAULT without advancing head,
    #     so the next read returns the exact same entry.
    fault_entry = payload(333, 850)
    h.write(fault_entry)
    h.read_fault()
    check(h.read() == fault_entry,
          "read after -EFAULT did not return the same entry")
    h.flush()

    # 5c. LOGGER_GET_NEXT_ENTRY_LEN across a wrap boundary matches every
    #     entry read in FIFO order across [head .. end) and into [0 .. tail).
    while h.model.tail >= h.model.head:
        h.write(payload(1200, 860))
    wrap_entry = payload(555, 861)
    h.write(wrap_entry)
    check(h.model.tail < h.model.head and h.model.end > h.model.head,
          f"expected wrapped state before next_len check, got {h.state()}")
    crossed = False
    while h.model.records:
        prev_head = h.model.head
        _, next_p = h.model.records[0]
        check(h.next_len() == h.model.HDR + len(next_p),
              "LOGGER_GET_NEXT_ENTRY_LEN mismatch across wrap")
        got = h.read()
        check(got == next_p,
              "read after LOGGER_GET_NEXT_ENTRY_LEN lost or mismatched entry")
        if prev_head > 0 and h.model.head == 0:
            crossed = True
    check(crossed, "wrap boundary was never crossed during 5c")
    check(h.next_len() == 0, "LOGGER_GET_NEXT_ENTRY_LEN non-zero after drain")
    h.flush()

    # 5d. Wrap when tail < head: force eviction of upper [head .. end)
    #     and trim only [0 .. entry_sz) of the lower region, preserving
    #     newer entries in [entry_sz .. old_tail).
    rng = random.Random(90000)
    saw_preserved_wrap = False
    for step in range(200):
        if rng.random() < 0.25:
            h.read()
            continue
        p = payload(rng.choice([40, 80, 100, 200, 500, 1000, 2000, 4000]),
                    900000 + step)
        esz = h.model.entry_size(p[:h.model.MAX_PAYLOAD])
        will_wrap_while_wrapped = (
            h.model.tail < h.model.head and
            h.model.tail + esz >= h.model.SIZE
        )
        old_tail = h.model.tail
        lower_before = sum(1 for off, _ in h.model.records if off < old_tail)
        h.write(p)
        if will_wrap_while_wrapped and lower_before > 0:
            st = h.state()
            lower_after = sum(1 for off, _ in h.model.records if 0 < off < old_tail)
            if lower_after > 0:
                check(st[1] == esz and st[2] == old_tail,
                      f"wrapped preservation did not set tail=esz, end=old_tail: {st} vs ({esz}, {old_tail})")
                saw_preserved_wrap = True
                break
    check(saw_preserved_wrap,
          "never observed tail < head wrap preserving newer lower entries")
    h.verify()
    h.log_len()
    h.next_len()
    expected = [p for _, p in h.model.records]
    for p in expected:
        check(h.read() == p, "FIFO order broken by wrapped preservation")
    check(h.model.records == [], "unread entries left after wrap preservation drain")
    h.log_len()
    h.flush()

    # 6. Fuzz: 3500 random operations with exact FIFO and header checks.
    rng = random.Random(0x3D5106)
    ops = 0
    wraps = 0
    wrapped_flushes = 0
    for i in range(3500):
        op = rng.random()
        st = h.model.head, h.model.tail
        if op < 0.72:
            size = rng.choice([1, 2, 7, 20, 64, 128, 300, 777, 1500, 2500,
                               rng.randrange(1, 4200)])
            h.write(payload(size, 10000 + i))
            if h.model.tail < h.model.head and st[1] >= st[0]:
                wraps += 1
        elif op < 0.96:
            if rng.random() < 0.08:
                h.read(cap=rng.randrange(1, 40))  # exercise -EINVAL short buffer
            else:
                h.read()
        elif op < 0.97:
            if h.model.tail < h.model.head:
                wrapped_flushes += 1
            h.flush()
        else:
            h.next_len()
            h.log_len()
        ops += 1
    # Drain whatever remains in exact FIFO order.
    while h.model.records:
        h.read()
    check(h.log_len() == 0, "fuzz drain left a non-zero log len")
    check(wraps > 0, "fuzz never exercised the wrap path")
    check(wrapped_flushes > 0, "fuzz never exercised flush while wrapped")
    h.close()

    print(f"logger: {ops} fuzz ops, {wraps} wraps, {wrapped_flushes} wrapped flushes")

done()
