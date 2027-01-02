/*
 * android_compat.c - make code compiled with glibc headers run under bionic.
 *
 * glibc-compiled objects reference a few libc symbols bionic spells
 * differently (__errno_location) or does not export as data (stdout/stderr).
 * The stdio functions are reimplemented on write(2) so no glibc FILE layout is
 * ever touched: only log diagnostics use them (device_linux, egl_pica).
 *
 * Phase 5: the C++ objects are built -fno-rtti -fno-exceptions with
 * hidden visibility and linked -nostdlib++ (build.sh), so nothing here
 * may drag in libstdc++ either; libGLES_pica.map exports egl/gl only.
 *
 * IMPORTANT: bionic libc *does* export fprintf/fwrite/puts/..., so a dlopen'ed
 * libGLES_pica.so must bind its own calls to these shims instead of libc's
 * (that is what -Wl,-Bsymbolic-functions in build.sh is for).  Otherwise libc's
 * fwrite() is handed the fake (FILE *)2 stderr above and dereferences address
 * 0x0e: that was the 2026-11-12 SIGSEGV in old nova_init_ex, before C3D_Init.
 * fwrite() therefore understands both the fake 0/1/2 streams (write(2)) and
 * real libc FILE *s from fopen() in the texture cache (fileno + write(2)).
 */
#define _GNU_SOURCE
/* <stdio.h> is deliberately NOT included: glibc's fortified header
 * (bits/stdio2-decl.h) requires its own __gnuc_va_list and conflicts
 * with the FILE/fprintf shims below (the old NovaGL build used the
 * vendored glibc headers where it compiled). Declare only what this
 * file needs; FILE stays opaque and the 0/1/2 fake streams are never
 * dereferenced by libc code (see the header note above). */
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <math.h>

typedef struct _IO_FILE FILE;
extern int fileno(FILE *stream);
extern int vsnprintf(char *str, size_t size, const char *format, va_list ap);
extern int snprintf(char *str, size_t size, const char *format, ...);

/* __errno_location: on ARM/Bionic, delegate to Bionic's real __errno()
 * (CM7's Bionic linker has no __tls_get_addr and syscalls set Bionic's
 * errno). On x86_64 --host-check (glibc), __errno() is not exported, so
 * fall back to a host TLS int. */
#ifdef __arm__
extern int *__errno(void);

int *__errno_location(void)
{
	return __errno();
}
#else
static __thread int pica_errno;

int *__errno_location(void)
{
	return &pica_errno;
}
#endif

/* Data symbols glibc code may reference; never dereferenced. */
FILE *stdin = (FILE *)0;
FILE *stdout = (FILE *)1;
FILE *stderr = (FILE *)2;

static int fd_of(FILE *f)
{
	return (f == stderr) ? 2 : 1;
}

/* liblog is present on every Android build; declared by hand so this file needs
 * no NDK headers.  Logcat mirrors whatever citrogx_linux/gles1 print to stderr, which
 * is what tells us how far GL initialisation got (fd 2 is /dev/null in an app).
 * The budget keeps a per-frame printf() from flooding the buffer. */
extern int __android_log_write(int prio, const char *tag, const char *text);
#define ANDROID_LOG_INFO 4
static int log_budget = 600;

static void logcat(const char *buf, int n)
{
	char line[240];
	int m;

	if (log_budget <= 0)
		return;
	log_budget--;
	m = (n < (int)sizeof(line) - 1) ? n : (int)sizeof(line) - 1;
	memcpy(line, buf, (size_t)m);
	line[m] = 0;
	while (m > 0 && (line[m - 1] == '\n' || line[m - 1] == '\r'))
		line[--m] = 0;
	if (m > 0)
		(void)__android_log_write(ANDROID_LOG_INFO, "pica", line);
}

static int emit(FILE *f, const char *buf, int n)
{
	int off = 0;
	while (off < n) {
		ssize_t w = write(fd_of(f), buf + off, (size_t)(n - off));
		if (w <= 0)
			break;
		off += (int)w;
	}
	logcat(buf, n);
	return n;
}

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
	char buf[2048];
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	if (n < 0)
		return n;
	if (n > (int)sizeof(buf) - 1)
		n = (int)sizeof(buf) - 1;
	return emit(f, buf, n);
}

int fprintf(FILE *f, const char *fmt, ...)
{
	va_list ap;
	int n;
	va_start(ap, fmt);
	n = vfprintf(f, fmt, ap);
	va_end(ap);
	return n;
}

/*
 * gcc -O2 turns fprintf(f, "literal\n") into fwrite("literal\n", 1, 19, f),
 * so the shim has to provide fwrite too - exactly 16 bytes of "[pica] ..."
 * were the first thing that init wrote when it crashed.
 */
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *f)
{
	size_t total, done = 0;
	int fd;

	if (size == 0 || nmemb == 0)
		return 0;
	total = size * nmemb;

	if (f == stdin || f == stdout || f == stderr) {
		emit(f, (const char *)ptr, (int)total);
		return nmemb;
	}

	/* a real FILE * from bionic fopen(): write through its descriptor */
	fd = fileno(f);
	if (fd < 0)
		return 0;
	while (done < total) {
		ssize_t w = write(fd, (const char *)ptr + done, total - done);
		if (w <= 0)
			break;
		done += (size_t)w;
	}
	return done / size;
}

int printf(const char *fmt, ...)
{
	va_list ap;
	int n;
	va_start(ap, fmt);
	n = vfprintf(stdout, fmt, ap);
	va_end(ap);
	return n;
}

int vprintf(const char *fmt, va_list ap)
{
	return vfprintf(stdout, fmt, ap);
}

int puts(const char *s)
{
	emit(stdout, s, (int)strlen(s));
	emit(stdout, "\n", 1);
	return 0;
}

int fputs(const char *s, FILE *f)
{
	emit(f, s, (int)strlen(s));
	return 0;
}

int fputc(int c, FILE *f)
{
	char ch = (char)c;
	return emit(f, &ch, 1);
}

int putchar(int c)
{
	return fputc(c, stdout);
}

int fflush(FILE *f)
{
	(void)f;
	return 0;
}

void __assert_fail(const char *assertion, const char *file, unsigned int line,
		   const char *function)
{
	char buf[512];
	int n = snprintf(buf, sizeof(buf), "Assertion failed: %s (%s:%u in %s)\n",
			 assertion, file, line, function);
	if (n > 0)
		emit(stderr, buf, n);
	abort();
}

/* ---- glibc spellings bionic does not have ---- */
#undef vsscanf
extern int vsscanf(const char *s, const char *fmt, va_list ap);

int __isoc23_vsscanf(const char *s, const char *fmt, va_list ap)
{
	return vsscanf(s, fmt, ap);
}

int __isoc23_sscanf(const char *s, const char *fmt, ...)
{
	va_list ap;
	int n;
	va_start(ap, fmt);
	n = __isoc23_vsscanf(s, fmt, ap);
	va_end(ap);
	return n;
}

int __isoc99_sscanf(const char *s, const char *fmt, ...);
int __isoc99_sscanf(const char *s, const char *fmt, ...)
{
	va_list ap;
	int n;
	va_start(ap, fmt);
	n = __isoc23_vsscanf(s, fmt, ap);
	va_end(ap);
	return n;
}

void sincosf(float x, float *s, float *c)
{
	*s = sinf(x);
	*c = cosf(x);
}

/* ---- GL debug entry points some callers probe for (inert stubs) ---- */
void glDebugMessageCallback(void *callback, const void *userParam)
{
	(void)callback; (void)userParam;
}
void glDebugMessageCallbackKHR(void *callback, const void *userParam)
{
	(void)callback; (void)userParam;
}
void glPushDebugGroup(unsigned int source, unsigned int id, int length, const char *message)
{
	(void)source; (void)id; (void)length; (void)message;
}
void glPopDebugGroup(void) {}

/* Referenced from the EGL extension lookup table. */
unsigned long long eglGetSystemTimeNV(void) { return 0; }
unsigned long long eglGetSystemTimeFrequencyNV(void) { return 1000000000ull; }
