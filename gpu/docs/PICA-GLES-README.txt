PICA200 GLES1 for Cyano3DS - 2026-11-12 (ENABLED on this card)

STATE OF THIS CARD
  * android/system.img   has /lib/egl/egl.cfg and /lib/egl/libGLES_pica.so
  * linux/initramfs      creates /dev/pica (mode 0666) in the hand-built /dev
  * linux/zImage and linux/nintendo3ds_ktr.dtb already carry CONFIG_CTR_PICA
    (the DTB is the one WITHOUT the extra bottom-screen simple-framebuffer)
  Result: SurfaceFlinger keeps composing with the software libagl, GLES apps
  (Angry Birds) get the PICA200.

WHAT WAS FIXED (libGLES_pica.so, 2026-11-12 08:28)
  libEGL's eglChooseConfig() asks *every* loaded implementation for configs,
  even one whose eglInitialize() failed, and then binary-searches the result
  in that implementation's config list.  The pica driver returned configs for
  SurfaceFlinger although it had deliberately not initialised there, so libEGL
  searched an empty list, failed the whole call with EGL_BAD_CONFIG (0x3005)
  and SurfaceFlinger died (black bottom screen).
  eglChooseConfig()/eglGetConfigs() now report "no configs" for the inert
  processes (surfaceflinger, system_server, zygote, app_process, ...).

TESTED IN 3BEANS (work/gpu-overnight/emu-test, same images as this card)
  * boot log: "libEGL: loaded /system/lib/egl/libGLES_pica.so",
    "libEGL: 1: eglInitialize(0x1) failed (EGL_NOT_INITIALIZED)" - that is the
    pica call from SurfaceFlinger, expected - and SurfaceFlinger then runs on
    libagl with 8 configs, PixelFlinger, and keeps flipping.  No EGL_BAD_CONFIG.
  * Angry Birds 2.1.1 renders the loading screen, menu and a level through the
    PICA with 0 "called unimplemented OpenGL ES API" lines.  The same APK on
    the software renderer logged 857 of those lines from the moment the level
    started (that is the spam this fixes).
  * Gallery still logs "Texture creation fail, glError 1280" - an app/NovaGL
    texture-format gap, unrelated to the EGL path.

REVERT (on a PC; /system is a read-only ext4 image)
  Apps back to the software renderer, driver kept for later:
      debugfs -w -R "rm /lib/egl/egl.cfg" android/system.img
  (with no egl.cfg libEGL falls back to libGLES_android.so)
  Full rollback to the pre-install state:
      cp CYANO3DS-backup-20261112/android/system.img android/system.img
      cp CYANO3DS-backup-20261112/linux/initramfs.cpio.gz linux/initramfs.cpio.gz

NOTES
  * The stock initramfs does not create /dev/pica (its /dev is a hand-built
    tmpfs, and the kernel's devtmpfs node does not survive).  port/scripts/
    mkinitramfs.sh now adds "pica" to the misc list, and this card's initramfs
    has the same change.
  * The kernel side is unchanged: CONFIG_CTR_PICA, the 16 MiB arena and the
    mode-0666 misc device.
