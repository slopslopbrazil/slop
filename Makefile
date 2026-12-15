# BYOND's Linux server is 32-bit, so the library is built -m32 (needs g++-multilib).
BYOND ?= $(HOME)/byond-516/byond
export LD_LIBRARY_PATH := $(BYOND)/bin:$(LD_LIBRARY_PATH)
PORT ?= 6000

CXXFLAGS = -m32 -std=c++20 -O2 -Wall -fPIC -I$(BYOND)/byondapi
LDFLAGS  = -m32 -shared $(BYOND)/bin/libbyond.so
SRC = $(wildcard src/*.cpp)
OBJ = $(SRC:src/%.cpp=build/%.o)

.PHONY: all run clean
all: libsim.so sim.dmb

build/%.o: src/%.cpp src/byond.h src/liquid.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -c $< -o $@

libsim.so: $(OBJ)
	$(CXX) $^ $(LDFLAGS) -o $@

# The procedural icons (fire, lighting), made by a host-side C++ tool (needs zlib).
GEN_ICONS = icons/fire.dmi icons/fire_still.dmi icons/fire_light.png icons/spark.png icons/smoke.png icons/lighting.png icons/glow.png \
            icons/white.png icons/lamp.png icons/air.png icons/vapor.png icons/steam.dmi icons/sparks.dmi icons/smoke.dmi icons/bubble.png icons/droplet_blood.png icons/px.png \
            icons/pool_blob.png icons/blood_drop.png icons/blood_stains.dmi icons/tracer.png icons/sword.png icons/cutmask.dmi icons/grass.dmi icons/energy.png icons/holemask.dmi \
            icons/field_lines.dmi icons/limitless.png icons/orb_core.png icons/orb_hole.dmi icons/sukuna_finger.png icons/slash.png icons/cleave_mark.png icons/flame_bow.dmi icons/flame_arrow.dmi icons/shock_ring.png icons/nextbot_face.png
build/icons: tools/icons.cpp
	@mkdir -p build
	$(CXX) -O2 -std=c++20 -Wall $< -lz -o $@
$(GEN_ICONS) &: build/icons
	build/icons icons

# sim.rsc caches the project's file list, so a new icon reads as missing until it is rebuilt.
sim.dmb: sim.dme $(GEN_ICONS) $(wildcard icons/*) $(wildcard sounds/*)
	rm -f sim.rsc
	$(BYOND)/bin/DreamMaker $<

# -trusted: call_ext() into a native library is refused in the default safe mode.
run: all
	$(BYOND)/bin/DreamDaemon sim.dmb $(PORT) -trusted -invisible

clean:
	rm -rf build libsim.so sim.dmb sim.rsc sim.lk sim.int
