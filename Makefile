CXXFLAGS += -std=c++17 -O2 -fno-math-errno -fno-trapping-math -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections -Wall -Wextra -fPIC -fvisibility=hidden -fvisibility-inlines-hidden
CPPFLAGS += -Iinclude -Ibuild
CFLAGS += -O2 -ffunction-sections -fdata-sections -Wall -Wextra
LDFLAGS_MIN := -Wl,--gc-sections -Wl,--as-needed -s

WL_PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null)
XDG_SHELL_XML := $(WL_PROTO_DIR)/stable/xdg-shell/xdg-shell.xml
XDG_OUTPUT_XML := $(WL_PROTO_DIR)/unstable/xdg-output/xdg-output-unstable-v1.xml
CURSOR_XML := $(WL_PROTO_DIR)/staging/cursor-shape/cursor-shape-v1.xml
TABLET_XML := $(firstword $(wildcard $(WL_PROTO_DIR)/stable/tablet/tablet-v2.xml \
                                     $(WL_PROTO_DIR)/unstable/tablet/tablet-unstable-v2.xml))
# The protocol became stable without changing.
DMABUF_XML := $(firstword $(wildcard $(WL_PROTO_DIR)/stable/linux-dmabuf/linux-dmabuf-v1.xml \
                                     $(WL_PROTO_DIR)/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml))
LAYER_SHELL_XML := protocols/wlr-layer-shell-unstable-v1.xml
LOCK_NOTIFY_XML := protocols/hyprland-lock-notify-v1.xml

PROTO_HDRS := build/cursor-shape-v1-client-protocol.h \
              build/xdg-shell-client-protocol.h \
              build/xdg-output-unstable-v1-client-protocol.h \
              build/wlr-layer-shell-unstable-v1-client-protocol.h \
              build/linux-dmabuf-v1-client-protocol.h \
              build/hyprland-lock-notify-v1-client-protocol.h
PROTO_SRCS := build/cursor-shape-v1-protocol.c build/tablet-v2-protocol.c \
              build/xdg-shell-protocol.c \
              build/xdg-output-unstable-v1-protocol.c \
              build/wlr-layer-shell-unstable-v1-protocol.c \
              build/linux-dmabuf-v1-protocol.c \
              build/hyprland-lock-notify-v1-protocol.c
PROTO_OBJS := $(PROTO_SRCS:.c=.o)

SPV_HDRS := build/pond_grid_comp_spv.h \
            build/pond_blit_vert_spv.h \
            build/pond_blit_frag_spv.h

all: libpond.so koi-lock koi-wallpaper build/koi-music

build:
	mkdir -p build

build/cursor-shape-v1-client-protocol.h: $(CURSOR_XML) | build
	wayland-scanner client-header $< $@
build/cursor-shape-v1-protocol.c: $(CURSOR_XML) | build
	wayland-scanner private-code $< $@
build/tablet-v2-protocol.c: $(TABLET_XML) | build
	wayland-scanner private-code $< $@

build/xdg-shell-client-protocol.h: $(XDG_SHELL_XML) | build
	wayland-scanner client-header $< $@
build/xdg-shell-protocol.c: $(XDG_SHELL_XML) | build
	wayland-scanner private-code $< $@

build/xdg-output-unstable-v1-client-protocol.h: $(XDG_OUTPUT_XML) | build
	wayland-scanner client-header $< $@
build/xdg-output-unstable-v1-protocol.c: $(XDG_OUTPUT_XML) | build
	wayland-scanner private-code $< $@

build/linux-dmabuf-v1-client-protocol.h: $(DMABUF_XML) | build
	wayland-scanner client-header $< $@
build/linux-dmabuf-v1-protocol.c: $(DMABUF_XML) | build
	wayland-scanner private-code $< $@

build/wlr-layer-shell-unstable-v1-client-protocol.h: $(LAYER_SHELL_XML) | build
	wayland-scanner client-header $< $@
build/wlr-layer-shell-unstable-v1-protocol.c: $(LAYER_SHELL_XML) | build
	wayland-scanner private-code $< $@

build/hyprland-lock-notify-v1-client-protocol.h: $(LOCK_NOTIFY_XML) | build
	wayland-scanner client-header $< $@
build/hyprland-lock-notify-v1-protocol.c: $(LOCK_NOTIFY_XML) | build
	wayland-scanner private-code $< $@

build/%.o: build/%.c $(PROTO_HDRS)
	$(CC) $(CFLAGS) -Ibuild -c $< -o $@

define SPV_TO_H
	glslc -O $< -o $@.spv
	python3 -c 'import sys; d=open(sys.argv[1],"rb").read(); n=sys.argv[2]; open(sys.argv[3],"w").write(f"inline constexpr unsigned char {n}[] = {{" + ",".join(str(b) for b in d) + f"}};\ninline constexpr unsigned int {n}_len = {len(d)};\n")' $@.spv $(1) $@
endef

build/pond_grid_comp_spv.h: shaders/pond_grid.comp | build
	$(call SPV_TO_H,pond_grid_comp_spv)

build/pond_blit_vert_spv.h: shaders/pond_blit.vert | build
	$(call SPV_TO_H,pond_blit_vert_spv)

build/pond_blit_frag_spv.h: shaders/pond_blit.frag | build
	$(call SPV_TO_H,pond_blit_frag_spv)

# Optimise the two frame rendering paths without growing the other binaries.
build/pond.o build/render.o: CXXFLAGS += -O3

# Share configuration and power detection between the daemon and the Python bindings.
COMMON := build/config.o build/power.o
DESKTOP := build/wallpaper.o build/render.o build/wayland.o build/hyprland.o build/lock_bridge.o build/dmabuf.o
$(DESKTOP): $(PROTO_HDRS) $(SPV_HDRS)
$(DESKTOP): CPPFLAGS += $(shell pkg-config --cflags wayland-client 2>/dev/null)

build/%.o: src/%.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

libpond.so: build/pond.o $(COMMON)
	$(CXX) -shared $^ -o $@ $(LDFLAGS_MIN) -ldl

build/music.o: CPPFLAGS += $(shell pkg-config --cflags libpulse 2>/dev/null)
build/koi-music: build/music.o
	$(CC) $< -o $@ $(LDFLAGS_MIN) $$(pkg-config --libs libpulse) -lm

koi-lock: build/lock.o
	$(CXX) $^ -o $@ $(LDFLAGS_MIN) -ldl

koi-wallpaper: $(DESKTOP) $(COMMON) $(PROTO_OBJS)
	$(CXX) $^ -o $@ $(LDFLAGS_MIN) $$(pkg-config --libs wayland-client) -ldl

clean:
	rm -rf build libpond.so koi-lock koi-wallpaper

.PHONY: all clean

build/test-fuzz_replay: tests/fuzz_replay.cpp build/config.o | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -MF $@.d $< build/config.o -o $@ -ldl

build/test-%: tests/%.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -MF $@.d $< -o $@ -ldl

-include $(wildcard build/*.d)

.PHONY: test
test: build/test-effects build/test-music build/test-weather build/test-damage build/test-golden build/test-fuzz_replay libpond.so
	./build/test-effects
	./build/test-music
	./build/test-weather
	./build/test-damage
	./build/test-golden
	./build/test-fuzz_replay
	PYTHONPATH=python python3 -B tests/config.py
	XDG_CONFIG_HOME="$(CURDIR)/build/test-config" python3 tests/terminal.py ./python/terminal.py

# These need a GPU, and are safe to run in a live session: nothing appears in it.
.PHONY: test-gpu
build/test-clock.so: tests/clock.c | build
	$(CC) -O2 -Wall -Wextra -shared -fPIC $< -o $@ -ldl
test-gpu: build/test-clock.so koi-wallpaper
	tests/buffers.sh

# Compare the working tree with an older commit. GUI can name a wrapper for the live part.
BASE ?= 581a892
.PHONY: bench
bench:
	python3 bench/frames.py $(BASE)
	$(GUI) python3 bench/live.py --base $(BASE)

install-cli: libpond.so
	python3 install --cli

install: all
	python3 install

uninstall:
	python3 install --uninstall

.PHONY: install install-cli uninstall
