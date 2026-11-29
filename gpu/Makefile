# Host-side (ARM guest) build of citro3d + the /dev/pica libctru shim.
CROSS   ?= arm-linux-gnueabi-
CC      := $(CROSS)gcc
CXX     := $(CROSS)g++
AR      := $(CROSS)ar
CFLAGS  := -O2 -g -march=armv6k -mtune=mpcore -mfloat-abi=softfp -mfpu=vfp \
           -fno-strict-aliasing -fno-common -std=gnu11 -Wall -Wno-unused-function \
           -Iinclude -Ishim -Ivendor/citro3d -include stddef.h -include 3ds.h
LDFLAGS := -static -Wl,--gc-sections -lm

CITRO   := vendor/citro3d
CITRO_SRC := $(wildcard $(CITRO)/*.c) $(wildcard $(CITRO)/maths/*.c)
CITRO_OBJ := $(patsubst $(CITRO)/%.c,out/citro_%.o,$(CITRO_SRC))

SHIM_SRC  := shim/shim.c shim/gpu.c shim/shbin.c shim/shaderProgram.c shim/nova_stubs.c shim/pvrtc.c
SHIM_OBJ  := $(patsubst shim/%.c,out/shim_%.o,$(SHIM_SRC))

NOVA_SRC := $(filter-out vendor/nova-src/nova_glfw.c,$(wildcard vendor/nova-src/*.c))
NOVA_OBJ := $(patsubst vendor/nova-src/%.c,out/nova_%.o,$(NOVA_SRC))
NOVA_CFLAGS := $(CFLAGS) -Ivendor/nova-include -Ivendor/nova-src -Iout/generated \
               -DNOVAGL_NO_SPLASHSCREEN=1 -DNOVAGL_FRAME_BUFFERS=1 -DNOVAGL_APP_SURFACE=0

all: out/tri out/gltest out/gtex out/gand out/etctest

out/citro_%.o: $(CITRO)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

out/shim_%.o: shim/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

out/nova_%.o: vendor/nova-src/%.c
	@mkdir -p out
	$(CC) $(NOVA_CFLAGS) -c $< -o $@

out/gltest.o: test/gltest.c
	@mkdir -p out
	$(CC) $(NOVA_CFLAGS) -c $< -o $@

out/gltest: out/gltest.o $(NOVA_OBJ) $(SHIM_OBJ) $(CITRO_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS)

out/gtex.o: test/gtex.c
	@mkdir -p out
	$(CC) $(NOVA_CFLAGS) -c $< -o $@

out/gtex: out/gtex.o $(NOVA_OBJ) $(SHIM_OBJ) $(CITRO_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS)

out/etctest.o: test/etctest.c
	@mkdir -p out
	$(CC) $(NOVA_CFLAGS) -c $< -o $@

out/etctest: out/etctest.o $(NOVA_OBJ) $(SHIM_OBJ) $(CITRO_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS)

AND_CFLAGS := $(NOVA_CFLAGS) -DNOVAGL_ANDROID=1 -DNOVA_SCREEN_W=320 -DNOVA_SCREEN_H=240

out/nova_and_%.o: vendor/nova-src/%.c
	@mkdir -p out
	$(CC) $(AND_CFLAGS) -c $< -o $@

out/gand.o: test/gand.c
	@mkdir -p out
	$(CC) $(AND_CFLAGS) -c $< -o $@

out/gand: out/gand.o $(patsubst vendor/nova-src/%.c,out/nova_and_%.o,$(NOVA_SRC)) $(SHIM_OBJ) $(CITRO_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS)

out/tri.o: test/tri.c
	@mkdir -p out
	$(CC) $(CFLAGS) -c $< -o $@

out/tri: out/tri.o $(SHIM_OBJ) $(CITRO_OBJ)
	$(CC) $^ -o $@ $(LDFLAGS)

clean:
	rm -f out/*.o out/nova_*.o out/tri out/citro_*.o out/citro_maths_*.o

.PHONY: all clean
