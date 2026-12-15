CXXFLAGS += -std=c++17 -O3 -fno-math-errno -fno-trapping-math -Wall -Wextra -fPIC
CFLAGS += -O3 -Wall -Wextra

WL_PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
XDG_SHELL_XML := $(WL_PROTO_DIR)/stable/xdg-shell/xdg-shell.xml
XDG_OUTPUT_XML := $(WL_PROTO_DIR)/unstable/xdg-output/xdg-output-unstable-v1.xml
LAYER_SHELL_XML := protocols/wlr-layer-shell-unstable-v1.xml

PROTO_HDRS := build/xdg-shell-client-protocol.h \
              build/xdg-output-unstable-v1-client-protocol.h \
              build/wlr-layer-shell-unstable-v1-client-protocol.h
PROTO_SRCS := build/xdg-shell-protocol.c \
              build/xdg-output-unstable-v1-protocol.c \
              build/wlr-layer-shell-unstable-v1-protocol.c
PROTO_OBJS := $(PROTO_SRCS:.c=.o)

SPV_HDRS := build/pond_grid_comp_spv.h \
            build/pond_blit_vert_spv.h \
            build/pond_blit_frag_spv.h

all: libpond.so koi-lock koi-wallpaper

build:
	mkdir -p build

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

libpond.so: pond.cpp
	$(CXX) $(CXXFLAGS) -shared $< -o $@ $$(pkg-config --cflags --libs cairo)

koi-lock: lock.cpp pond.cpp
	$(CXX) $(CXXFLAGS) $< -o $@ $$(pkg-config --cflags --libs cairo libpng)

koi-wallpaper: wallpaper.cpp pond.cpp vk_min.h vk_renderer.hpp $(PROTO_HDRS) $(PROTO_OBJS) $(SPV_HDRS)
	$(CXX) $(CXXFLAGS) -Ibuild wallpaper.cpp $(PROTO_OBJS) -o $@ \
		$$(pkg-config --cflags --libs wayland-client cairo libudev vulkan)

clean:
	rm -rf build libpond.so koi-lock koi-wallpaper

.PHONY: all clean

# Install for the current user. Keep the renderer, settings and helpers together.
appdir := $(HOME)/.local/lib/koi-pond
bindir := $(HOME)/.local/bin
datadir := $(or $(XDG_DATA_HOME),$(HOME)/.local/share)
configdir := $(or $(XDG_CONFIG_HOME),$(HOME)/.config)/koi-pond
modules := koi.py pond.py wallpaper.py fullscreen.py lockscreen.py

install: all
	install -d "$(appdir)" "$(bindir)" "$(datadir)/applications" "$(configdir)"
	install -m755 koi-wallpaper koi-lock integration/koi-pond "$(appdir)/"
	install -m644 libpond.so $(modules) "$(appdir)/"
	ln -sfn ../lib/koi-pond/koi-wallpaper "$(bindir)/koi-wallpaper"
	ln -sfn ../lib/koi-pond/koi-pond "$(bindir)/koi-pond"
	install -m644 integration/koi-pond.desktop "$(datadir)/applications/"
	test -e "$(configdir)/pond.toml" || install -m600 pond.toml "$(configdir)/pond.toml"

uninstall:
	rm -f "$(bindir)/koi-pond" "$(bindir)/koi-wallpaper" "$(datadir)/applications/koi-pond.desktop"
	rm -f $(foreach file,koi-wallpaper koi-lock koi-pond libpond.so $(modules),"$(appdir)/$(file)")
	-rmdir "$(appdir)"

.PHONY: install uninstall
