#!/usr/bin/env python3
# fix-cm6-camera.py - build the 3DS camera HAL into CM6's libcameraservice.
#
# Copies the tracked CameraHardwareN3ds.{cpp,h} (port/userland/camera/)
# into frameworks/base/camera/libcameraservice, applies the RGB565
# preview patch to stock Froyo CameraService.cpp (the patch formerly
# embedded in the standalone HAL build), and patches Android.mk so the
# framework build compiles CameraService.cpp + CameraHardwareN3ds.cpp
# with -DN3DS_FROYO (Froyo's entry point is openCameraHardware()), links
# libjpeg for the stills encoder, and never builds or links the stub
# camera library -- USE_CAMERA_STUB is forced false here, which also
# overrides BoardConfig's USE_CAMERA_STUB := true.  Froyo's bionic
# <new> lacks the extern "C++" block Gingerbread added, so a patched
# copy is placed in n3ds-froyo-shim/ beside the module and put on its
# include path (the in-tree equivalent of the standalone build's
# include shim), when the tree's <new> needs and allows it.
#
# Source-only: apply-cm6-device.sh runs this before `make`; packaging
# never compiles or inserts a HAL afterwards.
#
# Usage:
#   python3 port/scripts/fix-cm6-camera.py <CM6_DIR>
#
# Idempotent ([3ds] markers); refuses unknown/changed source before
# writing anything.

import pathlib
import sys

if len(sys.argv) != 2:
    print("usage: fix-cm6-camera.py <CM6 source tree>", file=sys.stderr)
    raise SystemExit(2)

CM_DIR = pathlib.Path(sys.argv[1])
DEST = (CM_DIR / "frameworks" / "base" / "camera" / "libcameraservice")
TRACKED = (pathlib.Path(__file__).resolve().parent.parent /
           "userland" / "camera")

MARK = "[3ds] N3DS camera HAL"
RGB_MARK = "N3DS_CAMERA_RGB565"

RGB_OLD = ("    // don't use a hardcoded format here\n"
           "    ISurface::BufferHeap buffers(w, h, w, h,\n"
           "                                 HAL_PIXEL_FORMAT_YCrCb_420_SP,\n")
RGB_NEW = ("""    /* N3DS_CAMERA_RGB565 (Cyano3DS, after Android3DS/Octoblimp): without a
     * copybit HAL, SurfaceFlinger draws preview buffers through libagl,
     * which shows YCbCr_420_SP as a grey luminance texture.  The 3DS camera
     * HAL delivers RGB565 and says so in the preview-format parameter. */
    int n3dsFormat = HAL_PIXEL_FORMAT_YCrCb_420_SP;
    const char *n3dsPreviewFormat = params.getPreviewFormat();
    if (n3dsPreviewFormat != NULL &&
        !strcmp(n3dsPreviewFormat, CameraParameters::PIXEL_FORMAT_RGB565))
        n3dsFormat = HAL_PIXEL_FORMAT_RGB_565;

    ISurface::BufferHeap buffers(w, h, w, h,
                                 n3dsFormat,
""")

SRC_BLOCK_OLD = ("LOCAL_SRC_FILES:=               \\\n"
                 "    CameraService.cpp\n")
SRC_BLOCK_NEW = ("LOCAL_SRC_FILES:=               \\\n"
                 "    CameraService.cpp           \\\n"
                 "    CameraHardwareN3ds.cpp\n")

LINK_BLOCK_OLD = ("ifeq ($(USE_CAMERA_STUB), true)\n"
                  "LOCAL_STATIC_LIBRARIES += libcamerastub\n"
                  "LOCAL_CFLAGS += -include CameraHardwareStub.h\n"
                  "else\n"
                  "LOCAL_SHARED_LIBRARIES += libcamera \n"
                  "endif\n")
LINK_BLOCK_NEW = ("# [3ds] N3DS camera HAL: CameraHardwareN3ds.cpp provides\n"
                  "# openCameraHardware(); the stub camera library is not\n"
                  "# built or linked, and libcamera is not linked either.\n")


def die(msg):
    print("fix-cm6-camera: error: %s" % msg, file=sys.stderr)
    raise SystemExit(1)


def shim_patch(text):
    """Froyo <new> shim exactly as the standalone build made it."""
    marker = "void* operator new(std::size_t);"
    if 'extern "C++"' in text or marker not in text:
        return None
    if "\n#endif // __NEW__" not in text:
        return None
    s = text.replace(marker, 'extern "C++" {\n' + marker, 1)
    s = s.replace("\n#endif // __NEW__",
                  "\n}  // extern C++\n\n#endif // __NEW__", 1)
    return ("/* [3ds] Froyo <new> shim: Froyo's bionic <new> lacks the\n"
            " * extern \"C++\" block Gingerbread added, so GCC 4.4 outside\n"
            " * the platform headers treats operator new as a C function.\n"
            " * Copied from bionic/libstdc++/include/new by\n"
            " * fix-cm6-camera.py; see that script for the transform. */\n" + s)


def main() -> int:
    hw_cpp = TRACKED / "CameraHardwareN3ds.cpp"
    hw_h = TRACKED / "CameraHardwareN3ds.h"
    for p in (hw_cpp, hw_h):
        if not p.is_file():
            die("tracked camera source missing: %s" % p)
    hw_cpp_s = hw_cpp.read_text(errors="replace")
    if "/dev/ctr_cam" not in hw_cpp_s or "N3DS_CAMERA_HAL" not in hw_cpp_s:
        die("tracked CameraHardwareN3ds.cpp lacks /dev/ctr_cam / "
            "N3DS_CAMERA_HAL markers: %s" % hw_cpp)

    svc_cpp = DEST / "CameraService.cpp"
    svc_h = DEST / "CameraService.h"
    android_mk = DEST / "Android.mk"
    for p in (svc_cpp, svc_h, android_mk):
        if not p.is_file():
            die("missing %s (wrong CM6_DIR?)" % p)

    # --- validate everything before writing anything ----------------------
    svc = svc_cpp.read_text()
    svc_patched = RGB_MARK in svc and "n3dsFormat" in svc
    if not svc_patched and svc.count(RGB_OLD) != 1:
        die("Froyo registerPreviewBuffers pattern not found exactly once "
            "in %s - refusing to guess" % svc_cpp)

    mk = android_mk.read_text()
    mk_patched = MARK in mk
    if mk_patched:
        if "CameraHardwareN3ds.cpp" not in mk:
            die("Android.mk carries the [3ds] camera marker but does not "
                "build CameraHardwareN3ds.cpp - refusing to guess")
    else:
        for anchor, what in (
                (SRC_BLOCK_OLD, "LOCAL_SRC_FILES CameraService.cpp block"),
                (LINK_BLOCK_OLD, "USE_CAMERA_STUB/libcamera link block"),
                ("LOCAL_MODULE:= libcameraservice", "libcameraservice module"),
                ('LOCAL_CFLAGS += -DLOG_TAG=\\"CameraService\\"\n',
                 "CameraService LOG_TAG cflags"),
                ("    libcutils \\\n    libmedia\n",
                 "libmedia in LOCAL_SHARED_LIBRARIES"),
                ("LOCAL_PATH:= $(call my-dir)\n", "LOCAL_PATH line")):
            if mk.count(anchor) != 1:
                die("expected exactly one %s in %s, found %d - "
                    "refusing to guess" % (what, android_mk, mk.count(anchor)))

    shim_src = CM_DIR / "bionic" / "libstdc++" / "include" / "new"
    shim_dst = DEST / "n3ds-froyo-shim" / "new"
    shim_text = None
    if not shim_dst.is_file() and shim_src.is_file():
        shim_text = shim_patch(shim_src.read_text(errors="replace"))
    use_shim = shim_dst.is_file() or shim_text is not None

    # --- copy the HAL sources ---------------------------------------------
    for name in ("CameraHardwareN3ds.cpp", "CameraHardwareN3ds.h"):
        (DEST / name).write_bytes((TRACKED / name).read_bytes())
    print("    libcameraservice: copied CameraHardwareN3ds.{cpp,h}")

    # --- RGB565 preview patch ---------------------------------------------
    if svc_patched:
        print("    CameraService.cpp: RGB565 preview patch already applied")
    else:
        svc_cpp.write_text(svc.replace(RGB_OLD, RGB_NEW, 1))
        print("    CameraService.cpp: RGB565 preview patch applied (%s)"
              % RGB_MARK)

    # --- <new> shim ---------------------------------------------------------
    if shim_text is not None:
        shim_dst.parent.mkdir(parents=True, exist_ok=True)
        shim_dst.write_text(shim_text)
        print("    n3ds-froyo-shim/new: Froyo <new> shim written")
    elif use_shim:
        print("    n3ds-froyo-shim/new: already present")
    else:
        print("    n3ds-froyo-shim: no usable bionic <new> found; "
              "building without the shim include")

    # --- Android.mk ---------------------------------------------------------
    if mk_patched:
        print("    Android.mk: already patched (%s)" % MARK)
        return 0
    mk = mk.replace("LOCAL_PATH:= $(call my-dir)\n",
                    "LOCAL_PATH:= $(call my-dir)\n"
                    "# [3ds] N3DS camera HAL: never build/link the stub\n"
                    "# camera here (overrides BoardConfig USE_CAMERA_STUB).\n"
                    "USE_CAMERA_STUB:=false\n", 1)
    mk = mk.replace(SRC_BLOCK_OLD, SRC_BLOCK_NEW, 1)
    mk = mk.replace("    libcutils \\\n    libmedia\n",
                    "    libcutils \\\n    libmedia \\\n    libjpeg\n", 1)
    cflags = ('LOCAL_CFLAGS += -DLOG_TAG=\\"CameraService\\"\n'
              "# [3ds] N3DS camera HAL: Froyo's CameraService calls\n"
              "# openCameraHardware(), provided by CameraHardwareN3ds.cpp\n"
              "# (-DN3DS_FROYO); the stills encoder needs libjpeg.\n"
              "LOCAL_CFLAGS += -DN3DS_FROYO\n"
              "LOCAL_C_INCLUDES += external/jpeg\n")
    if use_shim:
        cflags += "LOCAL_C_INCLUDES += $(LOCAL_PATH)/n3ds-froyo-shim\n"
    mk = mk.replace('LOCAL_CFLAGS += -DLOG_TAG=\\"CameraService\\"\n',
                    cflags, 1)
    mk = mk.replace(LINK_BLOCK_OLD, LINK_BLOCK_NEW, 1)
    android_mk.write_text(mk)
    print("    Android.mk: builds CameraHardwareN3ds.cpp, stub not linked")
    return 0


if __name__ == "__main__":
    sys.exit(main())
