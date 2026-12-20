/*
 * lights.c - Android lights HAL for the Nintendo 3DS
 *
 * Part of the Cyano3DS port (CyanogenMod 7.2, Android 2.3.7, API 10).
 *
 * CM7 has no lights HAL for this device, so the Settings > Display >
 * Brightness slider (PowerManager.setBacklightBrightness -> LightsService)
 * wrote nowhere.  The kernel half is drivers/platform/nintendo3ds/
 * ctr_backlight.c, which exposes each panel's LCD-block PWM as a standard
 * backlight class device (max_brightness 255):
 *
 *   /sys/class/backlight/ctr-bottom/brightness   Android (bottom) screen
 *   /sys/class/backlight/ctr-top/brightness      top (kernel console) screen
 *
 * Both panels are written with the same level so the two screens stay at the
 * same brightness, like the firmware/Luma setting did before Android ran.
 *
 * LightsService packs the level into all three colour channels (all equal),
 * so the usual weighted average, the formula from lights.h, gives the level
 * back exactly.  Only LIGHT_ID_BACKLIGHT reaches hardware: the 3DS has no
 * keyboard/button/notification light, so every other id is a successful
 * no-op (returning -EINVAL would leave a NULL device in LightsService; it
 * ignores those, but opening them keeps the framework's eyes on us).
 *
 * Android's screen timeout sends brightness 0 for screen off.  ctr_backlight.c
 * now treats that as a real blank: it switches the MCU backlight rails off
 * (both panels) and stops the PWM only afterwards, and brightness > 0 re-enables
 * the PWM/duty before the rails go back on (PMIC open-circuit protection).
 * No special HAL path is needed: writing the same level to both files is all
 * the HAL does, and a screen Android turned off stays off across a refused
 * suspend because the kernel tracks the desired display state.
 */

#define LOG_TAG "Lights3DS"

#include <cutils/log.h>
#include <hardware/hardware.h>
#include <hardware/lights.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * Both LCD panels.  The top screen is the kernel console, but it is still a
 * panel of the same console: the Settings brightness slider must drive it
 * together with the bottom screen instead of leaving it at Luma's boot value.
 */
static const char *const LCD_FILES[] = {
	"/sys/class/backlight/ctr-bottom/brightness",
	"/sys/class/backlight/ctr-top/brightness",
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_last_brightness = -1;
static int g_warned[2];

/* lights.h's recommended way to turn an ARGB colour into one brightness. */
static int rgb_to_brightness(struct light_state_t const *state)
{
	int color = state->color & 0x00ffffff;

	return ((77 * ((color >> 16) & 0x00ff)) +
		(150 * ((color >> 8) & 0x00ff)) +
		(29 * (color & 0x00ff))) >> 8;
}

static int write_int(const char *path, int value, int *warned)
{
	char buffer[16];
	int fd, bytes, amt, saved;

	fd = open(path, O_WRONLY);
	if (fd < 0) {
		saved = errno;
		if (!*warned) {
			LOGE("cannot open %s: %s", path, strerror(saved));
			*warned = 1;
		}
		return -saved;
	}

	bytes = snprintf(buffer, sizeof(buffer), "%d\n", value);
	amt = write(fd, buffer, bytes);
	saved = errno;
	close(fd);
	if (amt != bytes) {
		LOGE("cannot write %s to %s: %s", buffer, path, strerror(saved));
		return amt < 0 ? -saved : -EIO;
	}
	return 0;
}

static int set_light_backlight(struct light_device_t *dev,
			       struct light_state_t const *state)
{
	int brightness = rgb_to_brightness(state);
	int ret = 0, r;
	size_t i;

	if (brightness < 0)
		brightness = 0;
	if (brightness > 255)
		brightness = 255;

	pthread_mutex_lock(&g_lock);
	for (i = 0; i < sizeof(LCD_FILES) / sizeof(LCD_FILES[0]); i++) {
		r = write_int(LCD_FILES[i], brightness, &g_warned[i]);
		if (r)
			ret = r;
	}
	if (!ret && brightness != g_last_brightness) {
		LOGI("backlight %d (both panels)", brightness);
		g_last_brightness = brightness;
	}
	pthread_mutex_unlock(&g_lock);

	return ret;
}

/* No keyboard, button, battery or notification lights on a 3DS. */
static int set_light_none(struct light_device_t *dev,
			  struct light_state_t const *state)
{
	return 0;
}

static int close_lights(struct light_device_t *dev)
{
	free(dev);
	return 0;
}

static int open_lights(const struct hw_module_t *module, char const *name,
		       struct hw_device_t **device)
{
	int (*set_light)(struct light_device_t *dev,
			 struct light_state_t const *state);
	struct light_device_t *dev;

	if (!strcmp(LIGHT_ID_BACKLIGHT, name))
		set_light = set_light_backlight;
	else
		set_light = set_light_none;

	dev = calloc(1, sizeof(*dev));
	if (!dev)
		return -ENOMEM;

	dev->common.tag = HARDWARE_DEVICE_TAG;
	dev->common.version = 0;
	dev->common.module = (struct hw_module_t *)module;
	dev->common.close = (int (*)(struct hw_device_t *))close_lights;
	dev->set_light = set_light;

	*device = (struct hw_device_t *)dev;
	return 0;
}

static struct hw_module_methods_t lights_module_methods = {
	.open = open_lights,
};

const struct hw_module_t HAL_MODULE_INFO_SYM = {
	.tag = HARDWARE_MODULE_TAG,
	.version_major = 1,
	.version_minor = 0,
	.id = LIGHTS_HARDWARE_MODULE_ID,
	.name = "Nintendo 3DS lights module",
	.author = "Cyano3DS",
	.methods = &lights_module_methods,
};
