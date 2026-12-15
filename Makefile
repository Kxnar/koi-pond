CXXFLAGS += -std=c++17 -O2 -fno-math-errno -fno-trapping-math -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections -Wall -Wextra -fPIC
CFLAGS += -O2 -ffunction-sections -fdata-sections -Wall -Wextra
LDFLAGS_MIN := -Wl,--gc-sections -Wl,--as-needed -s

WL_PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null)
XDG_SHELL_XML := $(WL_PROTO_DIR)/stable/xdg-shell/xdg-shell.xml
XDG_OUTPUT_XML := $(WL_PROTO_DIR)/unstable/xdg-output/xdg-output-unstable-v1.xml
CURSOR_XML := $(WL_PROTO_DIR)/staging/cursor-shape/cursor-shape-v1.xml
TABLET_XML := $(WL_PROTO_DIR)/stable/tablet/tablet-v2.xml
LAYER_SHELL_XML := protocols/wlr-layer-shell-unstable-v1.xml

PROTO_HDRS := build/cursor-shape-v1-client-protocol.h \
              build/xdg-shell-client-protocol.h \
              build/xdg-output-unstable-v1-client-protocol.h \
              build/wlr-layer-shell-unstable-v1-client-protocol.h
PROTO_SRCS := build/cursor-shape-v1-protocol.c build/tablet-v2-protocol.c \
              build/xdg-shell-protocol.c \
              build/xdg-output-unstable-v1-protocol.c \
              build/wlr-layer-shell-unstable-v1-protocol.c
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

build/wlr-layer-shell-unstable-v1-client-protocol.h: $(LAYER_SHELL_XML) | build
	wayland-scanner client-header $< $@
build/wlr-layer-shell-unstable-v1-protocol.c: $(LAYER_SHELL_XML) | build
	wayland-scanner private-code $< $@

build/%.o: build/%.c $(PROTO_HDRS)
	$(CC) $(CFLAGS) -Ibuild -c $< -o $@

define SPV_TO_H
	glslc -O $< -o $@.spv
	python3 -c 'import sys; d=open(sys.argv[1],"rb").read(); n=sys.argv[2]; open(sys.argv[3],"w").write(f"static const unsigned char {n}[] = {{" + ",".join(str(b) for b in d) + f"}};\nstatic const unsigned int {n}_len = {len(d)};\n")' $@.spv $(1) $@
endef

build/pond_grid_comp_spv.h: shaders/pond_grid.comp | build
	$(call SPV_TO_H,pond_grid_comp_spv)

build/pond_blit_vert_spv.h: shaders/pond_blit.vert | build
	$(call SPV_TO_H,pond_blit_vert_spv)

build/pond_blit_frag_spv.h: shaders/pond_blit.frag | build
	$(call SPV_TO_H,pond_blit_frag_spv)

libpond.so: pond.cpp weather.hpp glyph_atlas.hpp
	$(CXX) $(CXXFLAGS) -shared $< -o $@ $(LDFLAGS_MIN) -ldl

build/koi-music: music.cpp spectrum.hpp beat.hpp | build
	$(CXX) $(CXXFLAGS) $$(pkg-config --cflags libpulse) -c $< -o $@.o
	$(CC) $@.o -o $@ $(LDFLAGS_MIN) $$(pkg-config --libs libpulse) -lm

koi-lock: lock.cpp pond.cpp weather.hpp glyph_atlas.hpp png_min.hpp lock_effects.hpp
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS_MIN) -ldl

koi-wallpaper: wallpaper.cpp pond.cpp weather.hpp glyph_atlas.hpp png_min.hpp local_weather.hpp effects.hpp beat.hpp lock_effects.hpp vk_min.h vk_renderer.hpp $(PROTO_HDRS) $(PROTO_OBJS) $(SPV_HDRS)
	$(CXX) $(CXXFLAGS) -Ibuild wallpaper.cpp $(PROTO_OBJS) -o $@ \
		$(LDFLAGS_MIN) $$(pkg-config --cflags --libs wayland-client) -ldl

clean:
	rm -rf build libpond.so koi-lock koi-wallpaper

.PHONY: all clean

build/test-effects: tests/effects.cpp pond.cpp weather.hpp glyph_atlas.hpp effects.hpp beat.hpp | build
	$(CXX) $(CXXFLAGS) $< -o $@ -ldl

build/test-music: tests/music.cpp spectrum.hpp beat.hpp | build
	$(CXX) $(CXXFLAGS) $< -o $@

build/test-weather: tests/weather.cpp pond.cpp weather.hpp | build
	$(CXX) $(CXXFLAGS) $< -o $@

.PHONY: test
test: build/test-effects build/test-music build/test-weather libpond.so
	./build/test-effects
	./build/test-music
	./build/test-weather
	XDG_CONFIG_HOME="$(CURDIR)/build/test-config" python3 tests/terminal.py ./terminal.py

# Install for the current user. Keep the renderer, settings and helpers together.
appdir := $(HOME)/.local/lib/koi-pond
bindir := $(HOME)/.local/bin
datadir := $(or $(XDG_DATA_HOME),$(HOME)/.local/share)
configdir := $(or $(XDG_CONFIG_HOME),$(HOME)/.config)/koi-pond
modules := koi.py pond.toml wallpaper.py fullscreen.py lockscreen.py

install-cli: libpond.so
	install -d "$(appdir)" "$(bindir)" "$(configdir)"
	install -m644 libpond.so pond.py "$(appdir)/"
	install -m755 terminal.py "$(appdir)/"
	ln -sfn ../lib/koi-pond/terminal.py "$(bindir)/koi"
	test -e "$(configdir)/pond.toml" || install -m600 pond.toml "$(configdir)/pond.toml"

install: all install-cli
	install -d "$(appdir)/build" "$(datadir)/applications"
	install -m755 koi-wallpaper koi-lock integration/koi-pond "$(appdir)/"
	install -m755 build/koi-music "$(appdir)/build/"
	install -m644 $(modules) "$(appdir)/"
	ln -sfn ../lib/koi-pond/koi-wallpaper "$(bindir)/koi-wallpaper"
	ln -sfn ../lib/koi-pond/koi-pond "$(bindir)/koi-pond"
	install -m644 integration/koi-pond.desktop "$(datadir)/applications/"

uninstall:
	rm -f "$(bindir)/koi"
	rm -f "$(bindir)/koi-pond" "$(bindir)/koi-wallpaper" "$(datadir)/applications/koi-pond.desktop"
	rm -f "$(appdir)/build/koi-music"
	-rmdir "$(appdir)/build" 2>/dev/null
	rm -f $(foreach file,koi-wallpaper koi-lock koi-pond libpond.so terminal.py pond.py $(modules),"$(appdir)/$(file)")
	-rmdir "$(appdir)"

.PHONY: install install-cli uninstall
