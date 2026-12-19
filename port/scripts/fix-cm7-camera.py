#!/usr/bin/env python3
# fix-cm7-camera.py - build the 3DS camera HAL into CM7's libcameraservice.
#
# Copies the tracked Gingerbread CameraService.{cpp,h} (already carrying
# the N3DS_CAMERA_RGB565 preview patch) and CameraHardwareN3ds.{cpp,h}
# into frameworks/base/services/camera/libcameraservice, and patches
# Android.mk so the framework build compiles CameraService.cpp +
# CameraHardwareN3ds.cpp, links libjpeg for the stills encoder, and
# never builds or links the stub camera library -- USE_CAMERA_STUB is
# forced false here (overriding BoardConfig's USE_CAMERA_STUB := true),
# and libcamera is not linked either: CameraHardwareN3ds.cpp provides
# HAL_getNumberOfCameras / HAL_getCameraInfo / HAL_openCameraHardware.
#
# Source-only: apply-cm7-device.sh runs this before `make`; packaging
# never compiles or inserts a HAL afterwards.
#
# Usage:
#   python3 port/scripts/fix-cm7-camera.py <CM7_DIR>
#
# Idempotent ([3ds] markers); refuses unknown/changed source before
# writing anything.

import pathlib
import sys

if len(sys.argv) != 2:
    print("usage: fix-cm7-camera.py <CM7 source tree>", file=sys.stderr)
    raise SystemExit(2)

CM_DIR = pathlib.Path(sys.argv[1])
DEST = (CM_DIR / "frameworks" / "base" / "services" / "camera" /
        "libcameraservice")
TRACKED = (pathlib.Path(__file__).resolve().parent.parent /
           "userland" / "camera")

MARK = "[3ds] N3DS camera HAL"

SRC_BLOCK_OLD = ("LOCAL_SRC_FILES:=               \\\n"
                 "    CameraService.cpp\n")
SRC_BLOCK_NEW = ("LOCAL_SRC_FILES:=               \\\n"
                 "    CameraService.cpp           \\\n"
                 "    CameraHardwareN3ds.cpp\n")

LINK_BLOCK_OLD = ("ifeq ($(USE_CAMERA_STUB), true)\n"
                  "LOCAL_STATIC_LIBRARIES += libcamerastub\n"
                  "else\n"
                  "LOCAL_SHARED_LIBRARIES += libcamera \n"
                  "endif\n")
LINK_BLOCK_NEW = ("# [3ds] N3DS camera HAL: CameraHardwareN3ds.cpp provides\n"
                  "# HAL_openCameraHardware(); the stub camera library is\n"
                  "# not built or linked, and libcamera is not linked.\n")

STUB_HEAD_OLD = "ifeq ($(USE_CAMERA_STUB),true)\n#\n# libcamerastub\n"
STUB_HEAD_NEW = ("# [3ds] N3DS camera HAL: CameraHardwareN3ds.cpp provides the\n"
                 "# HAL entry points; never build/link the stub camera,\n"
                 "# even if USE_CAMERA_STUB was set by BoardConfig.mk.\n"
                 "USE_CAMERA_STUB:=false\n"
                 "ifeq ($(USE_CAMERA_STUB),true)\n#\n# libcamerastub\n")

TRACKED_FILES = ("CameraService.cpp", "CameraService.h",
                 "CameraHardwareN3ds.cpp", "CameraHardwareN3ds.h")


def die(msg):
    print("fix-cm7-camera: error: %s" % msg, file=sys.stderr)
    raise SystemExit(1)


def main() -> int:
    for name in TRACKED_FILES:
        if not (TRACKED / name).is_file():
            die("tracked camera source missing: %s" % (TRACKED / name))
    svc_tracked = (TRACKED / "CameraService.cpp").read_text(
        errors="replace")
    hw_tracked = (TRACKED / "CameraHardwareN3ds.cpp").read_text(
        errors="replace")
    if "N3DS_CAMERA_RGB565" not in svc_tracked:
        die("tracked CameraService.cpp lacks the N3DS_CAMERA_RGB565 "
            "marker: %s" % (TRACKED / "CameraService.cpp"))
    if "/dev/ctr_cam" not in hw_tracked or "N3DS_CAMERA_HAL" not in hw_tracked:
        die("tracked CameraHardwareN3ds.cpp lacks /dev/ctr_cam / "
            "N3DS_CAMERA_HAL markers: %s"
            % (TRACKED / "CameraHardwareN3ds.cpp"))

    android_mk = DEST / "Android.mk"
    if not DEST.is_dir() or not android_mk.is_file():
        die("no libcameraservice Android.mk at %s (wrong CM7_DIR?)"
            % android_mk)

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
                (STUB_HEAD_OLD, "libcamerastub build header"),
                ("LOCAL_MODULE:= libcameraservice", "libcameraservice module"),
                ("    libsurfaceflinger_client\n",
                 "libsurfaceflinger_client in LOCAL_SHARED_LIBRARIES")):
            if mk.count(anchor) != 1:
                die("expected exactly one %s in %s, found %d - "
                    "refusing to guess" % (what, android_mk, mk.count(anchor)))

    # --- copy the tracked sources -----------------------------------------
    for name in TRACKED_FILES:
        (DEST / name).write_bytes((TRACKED / name).read_bytes())
    print("    libcameraservice: copied %s" % ", ".join(TRACKED_FILES))

    # --- Android.mk ---------------------------------------------------------
    if mk_patched:
        print("    Android.mk: already patched (%s)" % MARK)
        return 0
    mk = mk.replace(SRC_BLOCK_OLD, SRC_BLOCK_NEW, 1)
    mk = mk.replace("    libsurfaceflinger_client\n",
                    "    libsurfaceflinger_client \\\n    libjpeg\n", 1)
    mk = mk.replace("LOCAL_MODULE:= libcameraservice\n",
                    "LOCAL_MODULE:= libcameraservice\n"
                    "\n"
                    "# [3ds] N3DS camera HAL: jpeglib.h for the\n"
                    "# CameraHardwareN3ds.cpp stills encoder.\n"
                    "LOCAL_C_INCLUDES += external/jpeg\n", 1)
    mk = mk.replace(LINK_BLOCK_OLD, LINK_BLOCK_NEW, 1)
    mk = mk.replace(STUB_HEAD_OLD, STUB_HEAD_NEW, 1)
    android_mk.write_text(mk)
    print("    Android.mk: builds CameraHardwareN3ds.cpp, stub not linked")
    return 0


if __name__ == "__main__":
    sys.exit(main())
