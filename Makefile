# PSP build: compiles the game into EBOOT.PBP and writes the UMD image.
# A wrapper around CMakeLists.txt; the GameCube build uses configure.py and ninja.
#
#   make          configure if needed, build the game and write pack/pso.iso
#   make eboot    build/psp/EBOOT.PBP only
#   make pack     lay out pack/psp/ (the UMD contents)
#   make iso      pack/pso.iso (same as make)
#   make stubs    regenerate psp/stubs/ from what the game still lacks
#   make clean    remove build/psp/ and pack/

PSPDEV ?= /opt/pspdev
export PSPDEV

BUILD_DIR := build/psp
CMAKE     := cmake
PSP_CMAKE := $(PSPDEV)/bin/psp-cmake
PYTHON    := python3

# Ninja when available, CMake's default generator otherwise.
GENERATOR := $(if $(shell command -v ninja 2>/dev/null),-G Ninja,)

.PHONY: all configure eboot pack iso stubs clean

all: iso

$(BUILD_DIR)/CMakeCache.txt:
	$(PSP_CMAKE) -S . -B $(BUILD_DIR) $(GENERATOR)

configure: $(BUILD_DIR)/CMakeCache.txt

eboot: configure
	$(CMAKE) --build $(BUILD_DIR)

pack: configure
	$(CMAKE) --build $(BUILD_DIR) --target pack

iso: configure
	$(CMAKE) --build $(BUILD_DIR) --target iso

stubs: eboot
	$(PYTHON) psp/tools/gen_stubs.py $(BUILD_DIR)
	$(CMAKE) --build $(BUILD_DIR)

clean:
	rm -rf $(BUILD_DIR) pack
