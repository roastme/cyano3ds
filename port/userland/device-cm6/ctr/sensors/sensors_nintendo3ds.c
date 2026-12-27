/*
 * sensors_nintendo3ds.c - Android sensors HAL for the Old 3DS (CM6/Froyo)
 *
 * Part of the Cyano3DS port (CyanogenMod 6, Android 2.2, API 8).
 *
 * Froyo predates the Gingerbread sensors HAL that this port already has in
 * device/nintendo3ds/sensors: its module exposes two devices (a "control"
 * device and a "data" device) and pushes sensors_data_t records through a
 * socketpair instead of implementing poll().  The IIO side is the same:
 *
 *   accelerometer  MCU LIS331DLH, in_accel_*
 *   gyroscope      Old 3DS ITG-3200 (ctr_gyro.c), in_anglvel_*
 *
 * The kernel drivers are the contract: ctr_gyro.c supplies in_anglvel_en,
 * in_anglvel_scale and in_anglvel_*_calibbias (the zero-rate offset measured
 * by /bin/gyrocal), and mcu/accel.c supplies in_accel_en and in_accel_scale.
 * The HAL finds the devices by their channel attributes, not by iio:deviceN,
 * because the numbering is not stable across boots.
 *
 * Axis mapping is the one documented in docs/CM7.md and shared with the CM7
 * HAL: raw x is D-pad left, raw y is D-pad up, raw z points out of the
 * screen, so Android gets (-raw_x, +raw_y, -raw_z) for both sensors.
 *
 * License: Apache-2.0, like the Android HALs it implements.
 */

#define LOG_TAG "Sensors3DS"

#include <hardware/hardware.h>
#include <hardware/sensors.h>
#include <android/log.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>

/* Not cutils/log.h: Froyo's copy pulls in cutils/uio.h, which defines
 * struct iovec a second time after sys/socket.h already got it from
 * linux/uio.h.  The platform log ABI is the same either way. */
#ifndef LOG_TAG
#define LOG_TAG "Sensors3DS"
#endif
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)

#define IIO_DEVICES "/sys/bus/iio/devices"

#define ACCEL_HANDLE 0
#define GYRO_HANDLE  1
#define SENSOR_COUNT 2

/* One IIO device we can poll. */
struct sensor_desc {
	const char *prefix;		/* in_accel / in_anglvel */
	const char *name;
	const char *vendor;
	int type;
	int handle;
	float power;
	int min_delay_ms;

	bool present;
	char dir[256];
	float scale;
};

static struct sensor_desc g_desc[SENSOR_COUNT] = {
	{
		.prefix = "in_accel",
		.name = "LIS331DLH 3-axis accelerometer",
		.vendor = "STMicroelectronics",
		.type = SENSOR_TYPE_ACCELEROMETER,
		.handle = ACCEL_HANDLE,
		.power = 0.1f,
		.min_delay_ms = 20,
	},
	{
		.prefix = "in_anglvel",
		.name = "3-axis gyroscope",
		.vendor = "InvenSense",
		.type = SENSOR_TYPE_GYROSCOPE,
		.handle = GYRO_HANDLE,
		.power = 3.6f,
		.min_delay_ms = 10,
	},
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_scanned;
static struct sensor_t g_list[SENSOR_COUNT];
static int g_list_count;

static int64_t now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int read_text(const char *path, char *buf, size_t size)
{
	int fd;
	ssize_t n;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	n = read(fd, buf, size - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	return 0;
}

static bool file_exists(const char *path)
{
	return access(path, R_OK) == 0;
}

static void resolve_gyro_name(struct sensor_desc *d)
{
	char path[320], name[64];

	snprintf(path, sizeof(path), "%s/name", d->dir);
	if (read_text(path, name, sizeof(name)) < 0)
		return;

	if (strstr(name, "itg3200")) {
		d->name = "ITG-3200 3-axis gyroscope";
		d->vendor = "InvenSense";
	} else if (strstr(name, "itg1010")) {
		d->name = "ITG-1010 3-axis gyroscope";
		d->vendor = "InvenSense";
	} else if (strstr(name, "l3gd20")) {
		d->name = "L3GD20H 3-axis gyroscope";
		d->vendor = "STMicroelectronics";
	}
}

/* Find the two IIO devices and build the public sensor list. */
static void scan_sensors(void)
{
	DIR *dir;
	struct dirent *de;
	char path[384];
	int i;

	pthread_mutex_lock(&g_lock);
	if (g_scanned) {
		pthread_mutex_unlock(&g_lock);
		return;
	}

	dir = opendir(IIO_DEVICES);
	if (!dir) {
		LOGE("cannot open %s: %s", IIO_DEVICES, strerror(errno));
		pthread_mutex_unlock(&g_lock);
		return;
	}

	while ((de = readdir(dir)) != NULL) {
		if (strncmp(de->d_name, "iio:device", 10) != 0)
			continue;

		for (i = 0; i < SENSOR_COUNT; i++) {
			struct sensor_desc *d = &g_desc[i];
			char attr[64];
			bool ok = true;

			if (d->present)
				continue;

			snprintf(path, sizeof(path), "%s/%s", IIO_DEVICES,
				 de->d_name);
			snprintf(attr, sizeof(attr), "%s_x_raw", d->prefix);
			snprintf(path, sizeof(path), "%s/%s/%s", IIO_DEVICES,
				 de->d_name, attr);
			if (!file_exists(path))
				continue;
			snprintf(attr, sizeof(attr), "%s_y_raw", d->prefix);
			snprintf(path, sizeof(path), "%s/%s/%s", IIO_DEVICES,
				 de->d_name, attr);
			if (!file_exists(path))
				continue;
			snprintf(attr, sizeof(attr), "%s_z_raw", d->prefix);
			snprintf(path, sizeof(path), "%s/%s/%s", IIO_DEVICES,
				 de->d_name, attr);
			if (!file_exists(path))
				continue;
			/* Without _en the HAL cannot power the part, and a stale
			 * sensor_t would only make SensorService log errors. */
			snprintf(attr, sizeof(attr), "%s_en", d->prefix);
			snprintf(path, sizeof(path), "%s/%s/%s", IIO_DEVICES,
				 de->d_name, attr);
			if (!file_exists(path)) {
				LOGW("%s has no %s: not exposing it", d->prefix,
				     attr);
				continue;
			}
			snprintf(attr, sizeof(attr), "%s_scale", d->prefix);
			snprintf(path, sizeof(path), "%s/%s/%s", IIO_DEVICES,
				 de->d_name, attr);
			if (read_text(path, attr, sizeof(attr)) < 0 ||
			    atof(attr) <= 0.0f)
				ok = false;

			if (!ok)
				continue;

			snprintf(d->dir, sizeof(d->dir), "%s/%s", IIO_DEVICES,
				 de->d_name);
			d->scale = atof(attr);
			d->present = true;
			if (d->type == SENSOR_TYPE_GYROSCOPE)
				resolve_gyro_name(d);
			LOGI("%s at %s (scale %.9f)", d->name, d->dir,
			     d->scale);
		}
	}
	closedir(dir);

	g_list_count = 0;
	for (i = 0; i < SENSOR_COUNT; i++) {
		struct sensor_desc *d = &g_desc[i];
		struct sensor_t *s = &g_list[g_list_count];

		if (!d->present)
			continue;
		memset(s, 0, sizeof(*s));
		s->name = d->name;
		s->vendor = d->vendor;
		s->version = 1;
		s->handle = d->handle;
		s->type = d->type;
		s->maxRange = d->scale * 32768.0f;
		s->resolution = d->scale;
		s->power = d->power;
		g_list_count++;
	}

	if (g_list_count == 0)
		LOGW("no IIO accelerometer or gyroscope found");
	g_scanned = true;
	pthread_mutex_unlock(&g_lock);
}

/* ---- shared state between the control, data and sampling sides ---------- */

struct sensor_state {
	bool active;
	bool present;

	int raw_fd[3];
	char en_path[256];
	char raw_path[3][256];
	float scale;
	int type;
	int handle;
	int min_delay_ms;
	int delay_ms;			/* requested, clamped to min_delay_ms */
	int64_t next_ns;
};

struct sensors_ctx {
	struct sensor_state sensor[SENSOR_COUNT];
	pthread_mutex_t lock;
	pthread_t thread;
	bool thread_running;

	int write_fd;			/* sampling thread -> data device */
	int wake_fd[2];			/* control::wake() -> data::poll() */
	int data_fd;			/* data device's duplicate */
};

static struct sensors_ctx g_ctx = {
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.write_fd = -1,
	.data_fd = -1,
	.wake_fd = { -1, -1 },
};

static int write_iio(const char *path, int value)
{
	int fd;
	ssize_t n;

	fd = open(path, O_WRONLY);
	if (fd < 0)
		return -errno;
	n = write(fd, value ? "1" : "0", 1);
	close(fd);
	return n == 1 ? 0 : -EIO;
}

static int read_raw(int fd, int *value)
{
	char buf[32];
	char *end;
	ssize_t n;
	long v;

	n = pread(fd, buf, sizeof(buf) - 1, 0);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	errno = 0;
	v = strtol(buf, &end, 10);
	if (end == buf)
		return -1;
	*value = (int)v;
	return 0;
}

static void map_axis(const int raw[3], float scale, float out[3])
{
	out[0] = -raw[0] * scale;	/* D-pad left -> screen right */
	out[1] = raw[1] * scale;	/* D-pad up   -> screen up */
	out[2] = -raw[2] * scale;	/* gravity -> up vector */
}

static void *sample_thread(void *arg)
{
	struct sensors_ctx *ctx = arg;
	int64_t now;

	(void)ctx;

	for (;;) {
		bool running;
		int fd, i, delay = 20;

		pthread_mutex_lock(&g_ctx.lock);
		running = g_ctx.thread_running &&
			  g_ctx.write_fd >= 0;
		pthread_mutex_unlock(&g_ctx.lock);
		if (!running)
			break;

		now = now_ns();
		for (i = 0; i < SENSOR_COUNT; i++) {
			struct sensor_state *s = &g_ctx.sensor[i];
			sensors_data_t data;
			int raw[3];
			int ok;

			pthread_mutex_lock(&g_ctx.lock);
			ok = s->present && s->active && now >= s->next_ns;
			fd = ok ? g_ctx.write_fd : -1;
			if (ok) {
				s->next_ns = now +
					(int64_t)s->delay_ms * 1000000LL;
				if (s->delay_ms < delay)
					delay = s->delay_ms;
			}
			pthread_mutex_unlock(&g_ctx.lock);
			if (!ok)
				continue;

			if (read_raw(s->raw_fd[0], &raw[0]) < 0 ||
			    read_raw(s->raw_fd[1], &raw[1]) < 0 ||
			    read_raw(s->raw_fd[2], &raw[2]) < 0)
				continue;

			memset(&data, 0, sizeof(data));
			data.sensor = s->handle;
			map_axis(raw, s->scale, data.vector.v);
			data.vector.status = SENSOR_STATUS_ACCURACY_HIGH;
			data.time = now_ns();
			/* Best effort: a backed-up reader must not block the
			 * sampling of the other sensor. */
			if (write(fd, &data, sizeof(data)) !=
			    (ssize_t)sizeof(data) && errno != EAGAIN)
				LOGW("data write: %s", strerror(errno));
		}

		usleep(delay * 1000);
	}

	return NULL;
}

/* ---- control device ---------------------------------------------------- */

static native_handle_t *control_open_data_source(struct sensors_control_device_t *dev)
{
	int sv[2];
	native_handle_t *h;

	(void)dev;

	h = native_handle_create(1, 0);
	if (!h) {
		LOGE("native_handle_create failed");
		return NULL;
	}

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		LOGE("socketpair: %s", strerror(errno));
		native_handle_delete(h);
		return NULL;
	}

	pthread_mutex_lock(&g_ctx.lock);
	if (g_ctx.thread_running) {
		pthread_mutex_unlock(&g_ctx.lock);
		close(sv[0]);
		close(sv[1]);
		native_handle_delete(h);
		return NULL;
	}
	g_ctx.write_fd = sv[1];
	fcntl(g_ctx.write_fd, F_SETFL, O_NONBLOCK);
	g_ctx.thread_running = true;
	pthread_mutex_unlock(&g_ctx.lock);

	if (pthread_create(&g_ctx.thread, NULL, sample_thread, NULL) != 0) {
		pthread_mutex_lock(&g_ctx.lock);
		g_ctx.thread_running = false;
		g_ctx.write_fd = -1;
		pthread_mutex_unlock(&g_ctx.lock);
		close(sv[0]);
		close(sv[1]);
		native_handle_delete(h);
		return NULL;
	}

	h->data[0] = sv[0];
	return h;
}

static int control_close_data_source(struct sensors_control_device_t *dev)
{
	int i;

	(void)dev;

	pthread_mutex_lock(&g_ctx.lock);
	g_ctx.thread_running = false;
	pthread_mutex_unlock(&g_ctx.lock);
	pthread_join(g_ctx.thread, NULL);

	pthread_mutex_lock(&g_ctx.lock);
	if (g_ctx.write_fd >= 0)
		close(g_ctx.write_fd);
	g_ctx.write_fd = -1;
	for (i = 0; i < SENSOR_COUNT; i++) {
		if (!g_ctx.sensor[i].present || !g_ctx.sensor[i].active)
			continue;
		(void)write_iio(g_ctx.sensor[i].en_path, 0);
		g_ctx.sensor[i].active = false;
	}
	pthread_mutex_unlock(&g_ctx.lock);
	return 0;
}

static int control_activate(struct sensors_control_device_t *dev, int handle,
			    int enabled)
{
	struct sensor_state *s = NULL;
	int i, ret;

	(void)dev;

	pthread_mutex_lock(&g_ctx.lock);
	for (i = 0; i < SENSOR_COUNT; i++) {
		if (g_ctx.sensor[i].present &&
		    g_ctx.sensor[i].handle == handle) {
			s = &g_ctx.sensor[i];
			break;
		}
	}
	if (!s) {
		pthread_mutex_unlock(&g_ctx.lock);
		return -EINVAL;
	}

	ret = write_iio(s->en_path, !!enabled);
	if (!ret) {
		s->active = !!enabled;
		s->next_ns = enabled ? now_ns() : 0;
		LOGI("%s %s", enabled ? "enabled" : "disabled",
		     g_desc[i].name);
	} else {
		LOGE("cannot %s %s: %s", enabled ? "enable" : "disable",
		     g_desc[i].name, strerror(-ret));
	}
	pthread_mutex_unlock(&g_ctx.lock);
	return ret;
}

static int control_set_delay(struct sensors_control_device_t *dev, int32_t ms)
{
	int i;

	(void)dev;
	if (ms < 0)
		ms = 0;

	pthread_mutex_lock(&g_ctx.lock);
	for (i = 0; i < SENSOR_COUNT; i++) {
		struct sensor_state *s = &g_ctx.sensor[i];

		if (!s->present)
			continue;
		s->delay_ms = ms > s->min_delay_ms ? ms : s->min_delay_ms;
	}
	pthread_mutex_unlock(&g_ctx.lock);
	return 0;
}

static int control_wake(struct sensors_control_device_t *dev)
{
	char c = 'W';

	(void)dev;
	if (g_ctx.wake_fd[1] >= 0 &&
	    write(g_ctx.wake_fd[1], &c, 1) != 1)
		return -EIO;
	return 0;
}

static int control_close(struct hw_device_t *dev)
{
	(void)dev;
	return 0;
}

static struct sensors_control_device_t g_control_device;

/* ---- data device ------------------------------------------------------- */

static int data_open(struct sensors_data_device_t *dev, native_handle_t *nh)
{
	(void)dev;

	if (!nh || nh->numFds < 1)
		return -EINVAL;
	if (g_ctx.data_fd >= 0)
		close(g_ctx.data_fd);
	g_ctx.data_fd = dup(nh->data[0]);
	if (g_ctx.data_fd < 0)
		return -errno;
	return 0;
}

static int data_close(struct sensors_data_device_t *dev)
{
	(void)dev;
	if (g_ctx.data_fd >= 0) {
		close(g_ctx.data_fd);
		g_ctx.data_fd = -1;
	}
	return 0;
}

static int data_poll(struct sensors_data_device_t *dev, sensors_data_t *data)
{
	struct pollfd pfd[2];
	int ret;

	(void)dev;

	if (g_ctx.data_fd < 0)
		return -EINVAL;

	pfd[0].fd = g_ctx.data_fd;
	pfd[0].events = POLLIN;
	pfd[1].fd = g_ctx.wake_fd[0];
	pfd[1].events = POLLIN;

	ret = poll(pfd, 2, -1);
	if (ret < 0)
		return -errno;
	if (pfd[1].revents & POLLIN) {
		char buf[16];

		while (read(g_ctx.wake_fd[0], buf, sizeof(buf)) > 0)
			;
		return -EWOULDBLOCK;
	}
	if (!(pfd[0].revents & POLLIN))
		return -EAGAIN;

	{
		uint8_t *p = (uint8_t *)data;
		size_t left = sizeof(*data);

		while (left > 0) {
			ret = read(g_ctx.data_fd, p, left);
			if (ret < 0)
				return -errno;
			if (ret == 0)
				return -EIO;
			p += ret;
			left -= ret;
		}
	}
	return 0;
}

static int data_device_close(struct hw_device_t *dev)
{
	(void)dev;
	return 0;
}

static struct sensors_data_device_t g_data_device;

/* ---- module ------------------------------------------------------------ */

static int sensors_get_sensors_list(struct sensors_module_t *module,
				    struct sensor_t const **list)
{
	(void)module;
	scan_sensors();
	*list = g_list_count ? g_list : NULL;
	return g_list_count;
}

static int ctr_control_open(struct hw_module_t const *module,
				struct hw_device_t **device)
{
	(void)module;
	memset(&g_control_device, 0, sizeof(g_control_device));
	g_control_device.common.tag = HARDWARE_DEVICE_TAG;
	g_control_device.common.version = 0;
	g_control_device.common.module = (struct hw_module_t *)module;
	g_control_device.common.close = control_close;
	g_control_device.open_data_source = control_open_data_source;
	g_control_device.close_data_source = control_close_data_source;
	g_control_device.activate = control_activate;
	g_control_device.set_delay = control_set_delay;
	g_control_device.wake = control_wake;
	*device = &g_control_device.common;
	return 0;
}

static int ctr_data_open(struct hw_module_t const *module,
			     struct hw_device_t **device)
{
	(void)module;
	memset(&g_data_device, 0, sizeof(g_data_device));
	g_data_device.common.tag = HARDWARE_DEVICE_TAG;
	g_data_device.common.version = 0;
	g_data_device.common.module = (struct hw_module_t *)module;
	g_data_device.common.close = data_device_close;
	g_data_device.data_open = data_open;
	g_data_device.data_close = data_close;
	g_data_device.poll = data_poll;
	*device = &g_data_device.common;
	return 0;
}

static int sensors_device_open(const struct hw_module_t *module,
			       const char *name, struct hw_device_t **device)
{
	int i, ret = -EINVAL;

	if (g_ctx.wake_fd[0] < 0) {
		if (pipe(g_ctx.wake_fd) != 0)
			LOGE("wake pipe: %s", strerror(errno));
		else {
			fcntl(g_ctx.wake_fd[0], F_SETFL, O_NONBLOCK);
			fcntl(g_ctx.wake_fd[1], F_SETFL, O_NONBLOCK);
		}
	}

	scan_sensors();

	/* The descriptors are filled once; the per-device state (paths, fds,
	 * delays) is prepared here, before SensorService can activate one. */
	pthread_mutex_lock(&g_ctx.lock);
	for (i = 0; i < SENSOR_COUNT; i++) {
		struct sensor_desc *d = &g_desc[i];
		struct sensor_state *s = &g_ctx.sensor[i];
		static const char *const axis[3] = { "x", "y", "z" };
		int a;

		if (!d->present || s->present)
			continue;
		memset(s, 0, sizeof(*s));
		s->present = true;
		s->scale = d->scale;
		s->type = d->type;
		s->handle = d->handle;
		s->min_delay_ms = d->min_delay_ms;
		s->delay_ms = d->min_delay_ms;
		for (a = 0; a < 3; a++) {
			snprintf(s->raw_path[a], sizeof(s->raw_path[a]),
				 "%s/%s_%s_raw", d->dir, d->prefix, axis[a]);
			s->raw_fd[a] = open(s->raw_path[a], O_RDONLY);
			if (s->raw_fd[a] < 0) {
				int b;

				for (b = 0; b < a; b++)
					close(s->raw_fd[b]);
				for (b = 0; b < 3; b++)
					s->raw_fd[b] = -1;
				s->present = false;
				break;
			}
		}
		snprintf(s->en_path, sizeof(s->en_path), "%s/%s_en",
			 d->dir, d->prefix);
	}
	pthread_mutex_unlock(&g_ctx.lock);

	if (!strcmp(name, SENSORS_HARDWARE_CONTROL))
		ret = ctr_control_open(module, device);
	else if (!strcmp(name, SENSORS_HARDWARE_DATA))
		ret = ctr_data_open(module, device);

	return ret;
}

static struct hw_module_methods_t sensors_module_methods = {
	.open = sensors_device_open,
};

const struct sensors_module_t HAL_MODULE_INFO_SYM = {
	.common = {
		.tag = HARDWARE_MODULE_TAG,
		.version_major = 1,
		.version_minor = 0,
		.id = SENSORS_HARDWARE_MODULE_ID,
		.name = "Nintendo 3DS (Froyo) sensors",
		.author = "Cyano3DS",
		.methods = &sensors_module_methods,
	},
	.get_sensors_list = sensors_get_sensors_list,
};
