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
 * Boot handoff: the initramfs records the user's per-panel brightness choice
 * (CYANO3DS/brightness* card flags or Settings.System cyano3ds_brightness*)
 * in a state file before Android starts.  CM7's PowerManagerService applies
 * its own screen_brightness a few seconds into boot, which would otherwise
 * raise a panel the user deliberately dimmed (e.g. 1) back to 102.  While the
 * boot override is armed, the HAL honours those per-panel levels on a lit
 * screen; brightness 0 (screen off) always blanks both panels and leaves the
 * override armed so wake restores the chosen levels.  As soon as the user
 * changes brightness through PowerManager.setBacklightBrightness (Settings
 * slider, brightness widget, `service call power 17`), PowerManagerService
 * sets sys.cyano3ds.brightness_user=1, the HAL disarms the override, and both
 * panels follow CM7 normally again.
 */

#define LOG_TAG "Lights3DS"

#include <cutils/log.h>
#include <hardware/hardware.h>
#include <hardware/lights.h>
#include <sys/system_properties.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef PROP_VALUE_MAX
/* bionic's <sys/system_properties.h> defines this as 92; host test stubs
 * may omit it. */
#define PROP_VALUE_MAX 92
#endif

#ifndef CTR_BACKLIGHT_DIR
#define CTR_BACKLIGHT_DIR "/sys/class/backlight"
#endif
#ifndef CYANO3DS_BOOT_BRIGHTNESS_FILE
#define CYANO3DS_BOOT_BRIGHTNESS_FILE "/data/.cyano3ds-boot-brightness"
#endif
#ifndef CYANO3DS_BRIGHTNESS_USER_PROP
#define CYANO3DS_BRIGHTNESS_USER_PROP "sys.cyano3ds.brightness_user"
#endif
#define STR(x) #x
#define XSTR(x) STR(x)

/*
 * Both LCD panels.  The top screen is the kernel console, but it is still a
 * panel of the same console: the Settings brightness slider must drive it
 * together with the bottom screen instead of leaving it at Luma's boot value.
 */
static const char *const LCD_FILES[] = {
	XSTR(CTR_BACKLIGHT_DIR) "/ctr-bottom/brightness",
	XSTR(CTR_BACKLIGHT_DIR) "/ctr-top/brightness",
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_last_levels[2] = { -1, -1 };
static int g_warned[2];
static int g_boot_levels[2] = { -1, -1 };
static int g_boot_override = 1;
static int g_boot_read;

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

	fd = open(path, O_WRONLY | O_TRUNC);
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

/* Read the per-panel boot levels written by the initramfs.  Called once under
 * g_lock when the module is opened. */
static void read_boot_levels(void)
{
	char buf[64];
	int fd, n, bottom = -1, top = -1;

	fd = open(CYANO3DS_BOOT_BRIGHTNESS_FILE, O_RDONLY);
	if (fd < 0)
		return;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = '\0';
	if (sscanf(buf, "%d %d", &bottom, &top) == 2 &&
	    bottom >= -1 && bottom <= 255 && top >= -1 && top <= 255) {
		g_boot_levels[0] = bottom;
		g_boot_levels[1] = top;
		if (bottom < 0 && top < 0)
			g_boot_override = 0;
		else
			LOGI("boot brightness override: bottom %d, top %d (-1 = CM7)",
			     bottom, top);
	}
}

static int user_brightness_change(void)
{
	char value[PROP_VALUE_MAX];
	int len;

	/* bionic's __system_property_get copies len+1 bytes, with property
	 * values capped at PROP_VALUE_MAX-1 chars; value[] must be that large. */
	memset(value, 0, sizeof(value));
	len = __system_property_get(CYANO3DS_BRIGHTNESS_USER_PROP, value);
	if (len < 0 || len >= (int)sizeof(value))
		return 0;
	return len == 1 && !strcmp(value, "1");
}

static int set_light_backlight(struct light_device_t *dev,
			       struct light_state_t const *state)
{
	int brightness = rgb_to_brightness(state);
	int levels[2];
	int ret = 0, r;
	size_t i;

	if (brightness < 0)
		brightness = 0;
	if (brightness > 255)
		brightness = 255;

	pthread_mutex_lock(&g_lock);
	if (g_boot_override && user_brightness_change()) {
		g_boot_override = 0;
		LOGI("boot brightness override cleared (user brightness change)");
	}
	levels[0] = levels[1] = brightness;
	/* Screen off (brightness 0) must blank both panels even while the
	 * override is armed, and wake must restore the user's chosen levels. */
	if (g_boot_override && brightness > 0) {
		if (g_boot_levels[0] >= 0)
			levels[0] = g_boot_levels[0];
		if (g_boot_levels[1] >= 0)
			levels[1] = g_boot_levels[1];
	}
	for (i = 0; i < sizeof(LCD_FILES) / sizeof(LCD_FILES[0]); i++) {
		r = write_int(LCD_FILES[i], levels[i], &g_warned[i]);
		if (r)
			ret = r;
	}
	if (!ret && (levels[0] != g_last_levels[0] ||
		     levels[1] != g_last_levels[1])) {
		if (levels[0] != brightness || levels[1] != brightness)
			LOGI("backlight %d/%d (framework %d, boot override)",
			     levels[0], levels[1], brightness);
		else
			LOGI("backlight %d (both panels)", brightness);
		g_last_levels[0] = levels[0];
		g_last_levels[1] = levels[1];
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

	pthread_mutex_lock(&g_lock);
	if (!g_boot_read) {
		read_boot_levels();
		g_boot_read = 1;
	}
	pthread_mutex_unlock(&g_lock);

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
