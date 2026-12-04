# PSP build: compiles the game into EBOOT.PBP and writes the UMD image.
# A wrapper around CMakeLists.txt; the GameCube build uses configure.py and ninja.
#
#   make          configure if needed, build the game and write pack/pso.iso
#   make eboot    build/psp/EBOOT.PBP only
#   make pack     lay out pack/psp/ (the UMD contents)
#   make iso      pack/pso.iso (same as make)
#   make test     pack/pso.iso for testing: PSP_TRACE, GODMODE and PSP_LOG on
#   make stubs    regenerate psp/stubs/ from what the game still lacks
#   make clean    remove build/psp/ and pack/
#
# Options:
#   PSP_TRACE=on    trace game function entries to the log (psp/src/trace.c), for
#                   finding where the game stops; off by default
#   PSP_PROFILE=on  time the frame's phases, render passes and object classes
#                   and report them to the log (psp/src/profile.c); off by
#                   default. Use it without PSP_TRACE, which slows everything.
#                   PSP_PROFILE=fine adds the zones of every model and draw
#                   list (some 2000 a frame: their own cost shows in the times).
#   PSP_LOG=on      write the hardware debugging log, ms0:/PSO_UMD.TXT (boot
#                   probe, file opens, OSReport), when running from a UMD/ISO;
#                   on too with PSP_TRACE or PSP_PROFILE, off otherwise
#   PSP_LTO=on      link-time optimisation (about 370 KB smaller); off by default
#                   (unsafe for now: the decomp's cross-file mismatches break it)
#   PSP_NEAR=n      the 3D world's near plane at least n units away (default
#                   10): further keeps more of the big triangles the GE drops
#                   near the camera, and clips what is nearer (dolphin/gx.c)
#   GODMODE=on      testing: the local player takes no damage and every hit
#                   kills an enemy (TObjChara.cpp, subtract_actor_hp); off by
#                   default

PSPDEV ?= /opt/pspdev
export PSPDEV

BUILD_DIR := build/psp
CMAKE     := cmake
PSP_CMAKE := $(PSPDEV)/bin/psp-cmake
PYTHON    := python3

# Ninja when available, CMake's default generator otherwise.
GENERATOR := $(if $(shell command -v ninja 2>/dev/null),-G Ninja,)

PSP_TRACE ?= off
TRACE := $(if $(filter on ON On 1 yes YES true TRUE,$(PSP_TRACE)),ON,OFF)
PSP_PROFILE ?= off
PROFILE := $(if $(filter on ON On 1 yes YES true TRUE fine FINE,$(PSP_PROFILE)),ON,OFF)
PROFILE_FINE := $(if $(filter fine FINE,$(PSP_PROFILE)),ON,OFF)
PSP_LOG ?= off
MS_LOG := $(if $(filter on ON On 1 yes YES true TRUE,$(PSP_LOG)),ON,$(if $(filter ON,$(TRACE) $(PROFILE)),ON,OFF))
PSP_LTO ?= off
LTO := $(if $(filter on ON On 1 yes YES true TRUE,$(PSP_LTO)),ON,OFF)
PSP_NEAR ?= 10
GODMODE ?= off
GOD := $(if $(filter on ON On 1 yes YES true TRUE,$(GODMODE)),ON,OFF)

# Which options the build directory was configured with: a different
# PSP_TRACE or PSP_PROFILE configures it again (and rebuilds what it changes).
CONFIG_STAMP := $(BUILD_DIR)/.configured-trace-$(TRACE)-profile-$(PROFILE)-fine-$(PROFILE_FINE)-log-$(MS_LOG)-lto-$(LTO)-god-$(GOD)-near-$(PSP_NEAR)

.PHONY: all configure eboot pack iso test stubs clean

all: iso

$(CONFIG_STAMP):
	$(PSP_CMAKE) -S . -B $(BUILD_DIR) $(GENERATOR) -DPSO_PSP_TRACE=$(TRACE) -DPSO_PSP_PROFILE=$(PROFILE) -DPSO_PSP_PROFILE_FINE=$(PROFILE_FINE) -DPSO_PSP_MS_LOG=$(MS_LOG) -DPSO_PSP_LTO=$(LTO) -DPSO_PSP_GODMODE=$(GOD) -DPSO_PSP_WORLD_NEAR=$(PSP_NEAR)
	rm -f $(BUILD_DIR)/.configured-*
	touch $@

configure: $(CONFIG_STAMP)

eboot: configure
	$(CMAKE) --build $(BUILD_DIR)

pack: configure
	$(CMAKE) --build $(BUILD_DIR) --target pack

iso: configure
	$(CMAKE) --build $(BUILD_DIR) --target iso

# The testing image: traced, god mode, hardware log. Other options (PSP_NEAR,
# PSP_PROFILE, ...) pass through as usual.
test:
	$(MAKE) iso PSP_TRACE=on GODMODE=on PSP_LOG=on

stubs: eboot
	$(PYTHON) psp/tools/gen_stubs.py $(BUILD_DIR)
	$(CMAKE) --build $(BUILD_DIR)

clean:
	rm -rf $(BUILD_DIR) pack
