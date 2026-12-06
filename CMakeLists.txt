# PSP build of the Phantasy Star Online Episode I & II Plus decompilation.
#
# Compiles the game code under src/ with the PSP toolchain into EBOOT.PBP. The
# GameCube SDK, MSL C library, PowerPC runtime and MetroTRK under libs/ are not
# built: psp/ provides the platform layer the game calls instead.
#
# The game data is not linked into the executable. The `pack` target lays out
# the contents of a PSP UMD under pack/psp/ (the executable, PARAM.SFO and the
# disc files from orig/GPOE8P/), and the `iso` target writes them to
# pack/pso.iso for PPSSPP or custom firmware.
#
# Configure and build (PSPDEV must point at the PSP toolchain):
#   psp-cmake -S . -B build/psp -G Ninja
#   cmake --build build/psp            # EBOOT.PBP
#   cmake --build build/psp -t pack    # pack/psp/
#   cmake --build build/psp -t iso     # pack/pso.iso

cmake_minimum_required(VERSION 3.20)

project(pso_psp C CXX)

if(NOT PSP)
    message(FATAL_ERROR
        "This CMakeLists.txt builds the PSP version only. Configure with psp-cmake:\n"
        "  psp-cmake -S . -B build/psp -G Ninja\n"
        "The GameCube build uses configure.py and ninja.")
endif()

# Built for size, without debug information: a PSP-1000 has 24 MB for the
# code, the game's heaps and everything else. Debug builds: -DCMAKE_BUILD_TYPE=Debug.
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE MinSizeRel CACHE STRING "" FORCE)
endif()

set(PSO_TITLE "Phantasy Star Online Episode I and II Plus" CACHE STRING "Title shown in the PSP menu (no shell metacharacters: pspsdk passes it to a shell)")
set(PSO_DISC_ID "ULUS99999" CACHE STRING "Disc ID written to PARAM.SFO and UMD_DATA.BIN")
set(PSO_PACK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/pack/psp" CACHE PATH "Where the pack target lays out the UMD contents")
# The target is a PSP-1000: 24 MB of user memory. Later models (and PPSSPP)
# give a game that asks for it more; OFF makes PARAM.SFO ask for none, so
# PPSSPP runs the game within a PSP-1000's limit.
option(PSO_PSP_EXTENDED_MEMORY "Let the game use the extra memory of PSP-2000 and later (PARAM.SFO MEMSIZE=1); the target is the PSP-1000's 24 MB" OFF)
if(PSO_PSP_EXTENDED_MEMORY)
    set(PSO_PSP_MEMSIZE 1)
else()
    set(PSO_PSP_MEMSIZE 0)
endif()

set(PSO_ISO_PATH "${CMAKE_CURRENT_SOURCE_DIR}/pack/pso.iso" CACHE FILEPATH "The UMD image the iso target writes")

# The extracted GameCube disc: orig/GPOE8P/P-GPOE/ (wit) or orig/GPOE8P/full-extract/P-GPOE/.
set(PSO_DISC_FILES "" CACHE PATH "files/ directory of the extracted GameCube disc")
if(NOT PSO_DISC_FILES)
    foreach(candidate
            "${CMAKE_CURRENT_SOURCE_DIR}/orig/GPOE8P/P-GPOE/files"
            "${CMAKE_CURRENT_SOURCE_DIR}/orig/GPOE8P/full-extract/P-GPOE/files")
        if(IS_DIRECTORY "${candidate}")
            set(PSO_DISC_FILES "${candidate}" CACHE PATH "files/ directory of the extracted GameCube disc" FORCE)
            break()
        endif()
    endforeach()
endif()

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------

file(GLOB_RECURSE PSO_GAME_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

include(psp/cmake/excluded_sources.cmake)
foreach(excluded IN LISTS PSO_PSP_EXCLUDED_SOURCES)
    list(REMOVE_ITEM PSO_GAME_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/${excluded}")
endforeach()

# The PSP platform layer: hand-written code (psp/src/) and the generated stubs
# for what it does not implement yet (psp/stubs/, psp/tools/gen_stubs.py).
file(GLOB_RECURSE PSO_PSP_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/src/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/stubs/*.cpp")

# The runtime texture converter compiles the resource converter's texel code
# (psp/tools/psp_resources/native/texconv.c), which includes the layout header by name.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/psp/src/render/texture_runtime.c"
    PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/psp/src/dolphin")

# Dolphin SDK sources that are plain C and work unchanged on the PSP.
set(PSO_PSP_SDK_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/libs/dolphin/src/os/OSAlloc.c"     # the heap allocator over the arena
    "${CMAKE_CURRENT_SOURCE_DIR}/libs/dolphin/src/mtx/mtx44.c")     # C_MTXFrustum, C_MTXPerspective, C_MTXOrtho
# The SDK was built with -char unsigned; OSAlloc.c compares pointers as u32 (fine on a 32-bit PSP).
set_source_files_properties(${PSO_PSP_SDK_SOURCES} PROPERTIES COMPILE_OPTIONS "-funsigned-char;-Wno-compare-distinct-pointer-types")

# ---------------------------------------------------------------------------
# Compiler settings shared by the game code and the platform layer
# ---------------------------------------------------------------------------

add_library(pso_code_settings INTERFACE)

target_include_directories(pso_code_settings INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/libs/dolphin/include")

# The game's own view of the C library goes last, so newlib's headers (the C
# library that is actually linked) win and only the extras come from here.
target_compile_options(pso_code_settings INTERFACE
    "SHELL:-idirafter ${CMAKE_CURRENT_SOURCE_DIR}/include/clib"
    "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/psp/include/psp_compat.h"
    -G0                 # no $gp-relative small data: far more small globals than its 64 KB reach
    -fsigned-char       # the game code was built with -char signed
    -fno-strict-aliasing
    # PowerPC's divide gives a meaningless result on zero, where MIPS GCC adds a
    # trap; the game (MusyX's mixer among it) divides by zero now and then.
    -mno-check-zero-division
    # The decomp calls member functions on a null this where CodeWarrior's
    # code did (((TLobby *)0)->...), and reads through pointers it may have
    # nulled: GCC turns paths it proves dereference null into traps (break),
    # which inlining across files (LTO) finds at boot. Keep the code as written.
    -fno-isolate-erroneous-paths-dereference
    -fno-delete-null-pointer-checks
    # Floating-point literals as floats: in the game's float maths a literal
    # like 0.5 made the whole expression double, which the PSP (a single-
    # precision FPU) computes in software. f64 variables stay double.
    -fsingle-precision-constant
    # Every function and variable in its own section, so the linker drops the
    # ones nothing uses (--gc-sections below); no unwind tables (no exceptions).
    -ffunction-sections -fdata-sections
    -fno-asynchronous-unwind-tables -fno-unwind-tables
    # -fcheck-new: CodeWarrior skips the constructor when operator new returns
    # NULL (TParticle's full heap, say), and the game relies on it; GCC does not
    # check unless told to.
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-threadsafe-statics -fcheck-new>)

option(PSO_PSP_LAYOUT_ASSERTS "Keep the GameCube struct layout checks (LAYOUT_ASSERT)" OFF)
if(PSO_PSP_LAYOUT_ASSERTS)
    target_compile_definitions(pso_code_settings INTERFACE PSO_PSP_LAYOUT_ASSERTS)
endif()

# ---------------------------------------------------------------------------
# Game code
# ---------------------------------------------------------------------------

add_library(pso_game OBJECT ${PSO_GAME_SOURCES})

# The drawing and matrix paths, run hundreds of times a frame, are built for
# speed (-O2 after the build type's -Os wins): the rest stays small, the code
# has to fit a PSP-1000's 24 MB with the game's heaps.
file(GLOB PSO_PSP_HOT_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pso/render/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pso/math/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pso/system/MatrixStack.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pso/system/scene/TScene.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/src/render/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/src/dolphin/gx*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/src/dolphin/mtx.c")
set_source_files_properties(${PSO_PSP_HOT_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2")
target_link_libraries(pso_game PRIVATE pso_code_settings)

# Resources the game embeds in its code, converted for the PSP at build time
# (psp/tools/embedded_resources.py); the sources include them under __PSP__.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(PSO_EMBEDDED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(PSO_EMBEDDED_FILES
    "${PSO_EMBEDDED_DIR}/psp_embedded/lobby_font_texture_prs_data.inc"
    "${PSO_EMBEDDED_DIR}/psp_embedded/debug_font_texture_i4.inc"
    "${PSO_EMBEDDED_DIR}/psp_embedded/tables.inc")
file(GLOB PSO_RESOURCE_TOOL_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/tools/psp_resources/*.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/tools/psp_resources/formats/*.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/psp/tools/psp_resources/native/*")
add_custom_command(
    OUTPUT ${PSO_EMBEDDED_FILES}
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/psp/tools/embedded_resources.py"
            "${PSO_EMBEDDED_DIR}" --tools "${CMAKE_CURRENT_BINARY_DIR}/psp_resources_tools"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/psp/tools/embedded_resources.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/pso/system/MallocLoadFilePrc.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/pso/render/DebugFont.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/psp/src/dolphin/gx_texture_layout.h"
            ${PSO_RESOURCE_TOOL_SOURCES}
    COMMENT "Converting the resources embedded in the game code"
    VERBATIM)
add_custom_target(pso_embedded_resources DEPENDS ${PSO_EMBEDDED_FILES})
add_dependencies(pso_game pso_embedded_resources)
target_include_directories(pso_game PRIVATE "${PSO_EMBEDDED_DIR}")

# MusyX was compiled as C++ (-lang=c++), .c files included.
file(GLOB_RECURSE PSO_MUSYX_C_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/musyx/*.c")
set_source_files_properties(${PSO_MUSYX_C_SOURCES} PROPERTIES LANGUAGE CXX)

set_target_properties(pso_game PROPERTIES
    C_STANDARD 11
    C_EXTENSIONS ON
    CXX_STANDARD 98
    CXX_EXTENSIONS ON)

# CodeWarrior accepted what GCC calls errors in a few places (mismatched
# redeclarations, narrowing); the GameCube build is the one that checks them.
target_compile_options(pso_game PRIVATE -fpermissive -w)

# Function tracing (psp/src/trace.c): every game function logs its first entry
# and a watchdog prints the latest one every two seconds. For finding hangs;
# it slows the game down.
option(PSO_PSP_TRACE "Trace game function entries to the log" OFF)
if(PSO_PSP_TRACE)
    # Functions defined in headers (GXWGFifo's operators, GXVert.h, small
    # inline helpers) are left out: instrumenting every vertex word they
    # write made traced builds far slower than the game itself.
    target_compile_options(pso_game PRIVATE -finstrument-functions
        -finstrument-functions-exclude-file-list=/include/)
    # The game's own trace-only logging (#ifdef PSO_PSP_TRACE) needs it too.
    target_compile_definitions(pso_game PRIVATE PSO_PSP_TRACE)
endif()

# Frame profiling (psp/src/profile.c, psp/include/psp_profile.h): timed zones
# around the frame's phases, the render passes, each object class's run_task
# and render, and the GX waits, reported every 120 frames. Without function
# tracing, so the times are the game's own.
option(PSO_PSP_PROFILE "Time the frame's phases and report them to the log" OFF)
option(PSO_PSP_PROFILE_FINE "Also time every model and draw list (thousands of zones a frame)" OFF)
if(PSO_PSP_PROFILE)
    target_compile_definitions(pso_code_settings INTERFACE PSO_PSP_PROFILE)
    if(PSO_PSP_PROFILE_FINE)
        target_compile_definitions(pso_code_settings INTERFACE PSO_PSP_PROFILE_FINE)
    endif()
endif()

# The hardware debugging log (psp/src/dolphin/dvd.c): ms0:/PSO_UMD.TXT, for
# running from a UMD or ISO without PSPLink. Debugging builds only: release
# builds write nothing to the memory stick.
option(PSO_PSP_MS_LOG "Write the debugging log to ms0:/PSO_UMD.TXT" OFF)
if(PSO_PSP_MS_LOG)
    target_compile_definitions(pso_code_settings INTERFACE PSO_PSP_MS_LOG)
endif()

# Testing builds: the local player takes no damage and every hit kills an
# enemy, to get through the game quickly.
# The 3D world's near plane at least this far (psp/src/dolphin/gx.c).
set(PSO_PSP_WORLD_NEAR 10 CACHE STRING "Minimum near plane distance of the 3D world")
target_compile_definitions(pso_code_settings INTERFACE PSO_PSP_WORLD_NEAR=${PSO_PSP_WORLD_NEAR})

option(PSO_PSP_GODMODE "Local player takes no damage; hits kill enemies" OFF)
if(PSO_PSP_GODMODE)
    target_compile_definitions(pso_code_settings INTERFACE PSO_PSP_GODMODE)
endif()

# Link-time optimisation: the whole game optimised as one program (inlining
# the decomp's many small functions across files). About 370 KB smaller.
option(PSO_PSP_LTO "Optimise the whole program at link time" OFF)
if(PSO_PSP_LTO)
    target_compile_options(pso_code_settings INTERFACE -flto=auto)
endif()

# The game's main() becomes pso_main(); psp/src/main.cpp is the PSP entry point.
target_compile_definitions(pso_game PRIVATE main=pso_main)

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------

add_executable(pso ${PSO_PSP_SOURCES} ${PSO_PSP_SDK_SOURCES} $<TARGET_OBJECTS:pso_game>)
target_link_libraries(pso PRIVATE pso_code_settings)
# The save data names the card saves after the disc (card_savedata.c).
target_compile_definitions(pso PRIVATE PSO_DISC_ID="${PSO_DISC_ID}")
if(PSO_PSP_TRACE)
    target_compile_definitions(pso PRIVATE PSO_PSP_TRACE)
endif()
# Drops the code and data nothing references. The PSP linker script keeps the
# module information and the import stubs; the export table (module_start and
# module_info, from prxexports.o) has to be kept by naming it.
target_link_options(pso PRIVATE -Wl,--gc-sections -Wl,--undefined=__library_exports)
# pspGu's GE kicks go through gx.c, which sends fewer of them.
target_link_options(pso PRIVATE -Wl,--wrap=sceGeListUpdateStallAddr)
if(PSO_PSP_LTO)
    target_link_options(pso PRIVATE -flto=auto -Os)
endif()
set_target_properties(pso PROPERTIES
    C_STANDARD 11
    C_EXTENSIONS ON
    CXX_STANDARD 11
    CXX_EXTENSIONS ON)

target_link_libraries(pso PRIVATE
    pspdebug pspdisplay pspge pspctrl pspmp3 pspsascore pspaudio pspgu pspgum psppower pspumd psprtc
    pspnet pspnet_inet pspnet_apctl pspnet_resolver pspwlan psputility
    m)

create_pbp_file(
    TARGET pso
    TITLE "${PSO_TITLE}"
    BUILD_PRX)

# ---------------------------------------------------------------------------
# UMD contents: pack/psp/
# ---------------------------------------------------------------------------
#
#   UMD_DATA.BIN              disc ID
#   PSP_GAME/PARAM.SFO        title, disc ID, category UG (UMD game)
#   PSP_GAME/SYSDIR/EBOOT.BIN the executable (PRX)
#   PSP_GAME/SYSDIR/BOOT.BIN  same, for loaders that boot it
#   PSP_GAME/USRDIR/          the game data, as on the GameCube disc's files/

set(PSO_PACK_SFO "${CMAKE_CURRENT_BINARY_DIR}/pack/PARAM.SFO")
# Rewritten when a setting PARAM.SFO holds changes, so the SFO is made again.
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/pack/PARAM.SFO.settings"
     CONTENT "${PSO_TITLE}\n${PSO_DISC_ID}\nMEMSIZE=${PSO_PSP_MEMSIZE}\n")
add_custom_command(
    OUTPUT "${PSO_PACK_SFO}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/pack"
    COMMAND "${PSPDEV}/bin/mksfoex" -d MEMSIZE=${PSO_PSP_MEMSIZE} -s CATEGORY=UG -s "DISC_ID=${PSO_DISC_ID}"
            -s DISC_VERSION=1.00 -s APP_VER=01.00 -s PSP_SYSTEM_VER=6.60
            "${PSO_TITLE}" "${PSO_PACK_SFO}"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/pack/PARAM.SFO.settings"
    VERBATIM)

set(PSO_PACK_UMD_DATA "${CMAKE_CURRENT_BINARY_DIR}/pack/UMD_DATA.BIN")
add_custom_command(
    OUTPUT "${PSO_PACK_UMD_DATA}"
    COMMAND ${CMAKE_COMMAND} -DID=${PSO_DISC_ID} -DOUT=${PSO_PACK_UMD_DATA}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/psp/cmake/umd_data.cmake"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/psp/cmake/umd_data.cmake"
    VERBATIM)

add_custom_target(pack_exe
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PSO_PACK_DIR}/PSP_GAME/SYSDIR"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:pso>.prx" "${PSO_PACK_DIR}/PSP_GAME/SYSDIR/EBOOT.BIN"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:pso>.prx" "${PSO_PACK_DIR}/PSP_GAME/SYSDIR/BOOT.BIN"
    # For PSPLink over USB: ./pack/psp/PSP_GAME/SYSDIR/pso.prx reads the data
    # from the USRDIR next to it (host0:), no disc needed.
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:pso>.prx" "${PSO_PACK_DIR}/PSP_GAME/SYSDIR/pso.prx"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PSO_PACK_SFO}" "${PSO_PACK_DIR}/PSP_GAME/PARAM.SFO"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PSO_PACK_UMD_DATA}" "${PSO_PACK_DIR}/UMD_DATA.BIN"
    DEPENDS pso "${PSO_PACK_SFO}" "${PSO_PACK_UMD_DATA}"
    COMMENT "Laying out the executable under ${PSO_PACK_DIR}"
    VERBATIM)

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)

if(PSO_DISC_FILES)
    # Converts every disc file into what the game reads natively on the PSP
    # (psp/tools/psp_resources.py); unchanged files are not converted again.
    add_custom_target(pack_data
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/psp/tools/psp_resources.py"
                "${PSO_DISC_FILES}" "${PSO_PACK_DIR}/PSP_GAME/USRDIR"
                --cache "${CMAKE_CURRENT_BINARY_DIR}/psp_resources.json"
        COMMENT "Converting the game data from ${PSO_DISC_FILES}"
        VERBATIM)
else()
    add_custom_target(pack_data
        COMMAND ${CMAKE_COMMAND} -E echo
                "No extracted disc found under orig/GPOE8P/; set PSO_DISC_FILES to its files/ directory."
        COMMAND ${CMAKE_COMMAND} -E false
        VERBATIM)
endif()

add_custom_target(pack DEPENDS pack_exe pack_data)

# ---------------------------------------------------------------------------
# UMD image: pack/pso.iso
# ---------------------------------------------------------------------------
#
# An ISO 9660 image of pack/psp/ for PPSSPP and the ISO drivers of custom
# firmware. EBOOT.BIN is an unsigned PRX: custom firmware and PPSSPP boot it,
# official firmware does not (PrxEncrypter cannot sign a PRX this large).

add_custom_target(iso
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/psp/tools/mkiso.py"
            "${PSO_PACK_DIR}" "${PSO_ISO_PATH}" --volume-id "${PSO_DISC_ID}"
            # PSPLink's copy of the game: an extra (lowercase) name next to
            # the boot files kept firmware from starting the image (80010002).
            --exclude PSP_GAME/SYSDIR/pso.prx
    DEPENDS pack "${CMAKE_CURRENT_SOURCE_DIR}/psp/tools/mkiso.py"
    COMMENT "Writing ${PSO_ISO_PATH}"
    VERBATIM)
