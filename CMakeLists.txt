cmake_minimum_required(VERSION 3.16)
project(Duke3D VERSION 0.1.0 LANGUAGES C)

# Build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Find SDL2 — on Windows, fall back to the vendored SDL2-devel-VC copy if the
# user did not set SDL2_DIR explicitly. The SDL2-devel-VC zip places its
# CMake config at <root>/cmake/sdl2-config.cmake and the runtime DLL at
# <root>/lib/x64/SDL2.dll. The version is derived from build.mk so this stays
# in sync with the Makefile / tools/win_build.ps1 / tools/get_sdl2_mingw.sh.
if(WIN32 AND (NOT DEFINED SDL2_DIR OR SDL2_DIR STREQUAL ""))
    set(_sdl2_version "2.30.9")  # fallback if build.mk goes missing
    if(EXISTS "${CMAKE_SOURCE_DIR}/build.mk")
        file(STRINGS "${CMAKE_SOURCE_DIR}/build.mk" _bmk_sdl
             REGEX "^[ \t]*SDL2_VERSION[ \t]*=[ \t]*[^ \t#]+")
        if(_bmk_sdl)
            string(REGEX REPLACE "^[ \t]*SDL2_VERSION[ \t]*=[ \t]*([^ \t#]+).*$"
                                 "\\1" _sdl2_version "${_bmk_sdl}")
        endif()
        unset(_bmk_sdl)
    endif()
    set(_vendored_sdl2_cmake
        "${CMAKE_SOURCE_DIR}/third_party/SDL2-${_sdl2_version}/cmake")
    if(EXISTS "${_vendored_sdl2_cmake}/sdl2-config.cmake")
        set(SDL2_DIR "${_vendored_sdl2_cmake}"
            CACHE PATH "Path to vendored SDL2 CMake config" FORCE)
        message(STATUS "Using vendored SDL2 ${_sdl2_version} from ${SDL2_DIR}")
    endif()
    unset(_vendored_sdl2_cmake)
    unset(_sdl2_version)
endif()

find_package(SDL2 REQUIRED)

# Optionally find SDL2_mixer
find_package(SDL2_mixer QUIET)

# Platform defines
if(WIN32)
    add_compile_definitions(PLATFORM_WIN32 _CRT_SECURE_NO_WARNINGS)
else()
    add_compile_definitions(PLATFORM_UNIX)
endif()

add_compile_definitions(SUPERBUILD)

# Static-analysis (SAST) opt-in. When ON, the MSVC build re-enables the
# pointer/integer truncation warnings that the normal /W0 build suppresses.
# These flag the 32-bit long <-> 64-bit pointer truncation hazards that this
# 1996-era code is prone to under Win64 (the historical renderer crash class).
# The default build is unaffected (stays /W0).
option(ATOMIC_SAST "Enable MSVC truncation/static-analysis warnings" OFF)
option(ATOMIC_SAST_ANALYZE "Also run MSVC /analyze (slower)" OFF)

# Source files — keep in sync with build.mk
set(ENGINE_SRCS
    SRC/ENGINE.C
    SRC/CACHE1D.C
    SRC/MMULTI.C
)

set(GAME_SRCS
    source/GAME.C
    source/ACTORS.C
    source/GAMEDEF.C
    source/GLOBAL.C
    source/MENUES.C
    source/PLAYER.C
    source/PREMAP.C
    source/SECTOR.C
    source/SOUNDS.C
    source/RTS.C
    source/CONFIG.C
    source/ANIMLIB.C
)

set(COMPAT_SRCS
    compat/sdl_driver.c
    compat/audio_stub.c
    compat/mact_stub.c
    compat/hud.c
    compat/maxtiles_engine_value.c
    compat/maxtiles_game_value.c
    compat/maxtiles_guard.c
    compat/sha256.c
    compat/ctf.c
)

# Platform-specific socket abstraction layer (net-r15-socket-compat)
if(WIN32)
    list(APPEND COMPAT_SRCS compat/net_socket_win32.c)
else()
    list(APPEND COMPAT_SRCS compat/net_socket_posix.c)
endif()

# Force C language for uppercase .C files (GCC treats .C as C++)
set_source_files_properties(${ENGINE_SRCS} ${GAME_SRCS} PROPERTIES LANGUAGE C)

# Create executable
add_executable(duke3d ${ENGINE_SRCS} ${GAME_SRCS} ${COMPAT_SRCS})

# Windows application icon (Game Hacking Village store icon) embedded via .rc
if(WIN32)
    enable_language(RC)
    target_sources(duke3d PRIVATE app_icon.rc)
endif()

# Enable LTO in release builds for parity with Makefile
include(CheckIPOSupported)
check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_msg)
if(_ipo_ok AND CMAKE_BUILD_TYPE STREQUAL "Release")
	set_property(TARGET duke3d PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

# GUI subsystem on Windows: no console window pops up on launch (seamless).
# SDL2main provides the WinMain->main bridge. Startup/crash diagnostics still go
# to atomic_shell_startup.log, so nothing is lost by dropping the console.
# Also disable ASLR (/DYNAMICBASE:NO) so addresses are stable for trainer/Cheat Engine use.
if(WIN32)
    set_target_properties(duke3d PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
        # GUI subsystem (no console) but keep the engine's plain main() as the
        # entry via the CRT startup, so we don't need SDL2main's WinMain/SDL_main
        # bridge (which fails to link here).
        target_link_options(duke3d PRIVATE /DYNAMICBASE:NO /FIXED /ENTRY:mainCRTStartup)

        # Opt-in symbolized release build for crash diagnosis. OFF by default so
        # shipped CTF binaries stay symbol-free; enable with
        # -DDUKE3D_RELEASE_SYMBOLS=ON to emit duke3d.pdb + duke3d.map beside the
        # exe while KEEPING /O2 + LTO, so a reproduced crash still faults at the
        # same logic but the in-engine crash handler (compat.h SymFromAddr /
        # StackWalk64) prints named backtrace frames. /OPT:REF,ICF are re-asserted
        # because /DEBUG disables them by default (keeps the binary layout tight).
        option(DUKE3D_RELEASE_SYMBOLS "Emit PDB + MAP for optimized crash diagnosis" OFF)
        if(DUKE3D_RELEASE_SYMBOLS)
            target_compile_options(duke3d PRIVATE /Zi)
            target_link_options(duke3d PRIVATE /DEBUG /MAP /OPT:REF /OPT:ICF)
        endif()
    endif()
endif()

# Include directories
target_include_directories(duke3d PRIVATE
    ${CMAKE_SOURCE_DIR}/compat
    ${CMAKE_SOURCE_DIR}/SRC
    ${CMAKE_SOURCE_DIR}/source
)

# SDL2 includes (only needed when using old-style variables)
if(NOT TARGET SDL2::SDL2)
    target_include_directories(duke3d PRIVATE ${SDL2_INCLUDE_DIRS})
endif()

# Compiler-specific flags
if(MSVC)
    if(ATOMIC_SAST)
        # SAST mode: force-enable the truncation warnings even though the rest
        # of the tree is noisy. C4311/C4312/C4302/C4826 are the crash-class
        # (pointer<->long truncation + sign-extension); C4244/C4267 are narrowing.
        target_compile_options(duke3d PRIVATE
            /W3
            /w14311 /w14312 /w14302 /w14826 /w14244 /w14267)
        if(ATOMIC_SAST_ANALYZE)
            # Full /analyze (NOT /analyze:only - :only skips codegen, which both
            # drops the C4xxx truncation warnings and breaks the Ninja link).
            target_compile_options(duke3d PRIVATE /analyze)
        endif()
    else()
        target_compile_options(duke3d PRIVATE /W0)
    endif()
    set_source_files_properties(${COMPAT_SRCS} PROPERTIES COMPILE_FLAGS "/std:c11")
    # Note: do NOT add /Tc or /TC here. The LANGUAGE C source property set
    # above already makes MSVC compile uppercase .C files as C. Adding /Tc
    # as a COMPILE_FLAGS string causes "D8036: /Fo not allowed with
    # multiple source files" because bare /Tc swallows the next token.
else()
    # GCC/Clang: legacy code uses gnu89, compat uses gnu11
    # Note: each file gets exactly ONE set_source_files_properties() call with
    # its full option list. CMake 4.x's Ninja generator has two related bugs
    # (reproduced independently of this project, not specific to it):
    #  1) COMPILE_OPTIONS set via a single multi-file call is silently dropped.
    #  2) A second APPEND call on the same file clobbers (does not merge with)
    #     the first call's value instead of appending to it.
    # Building the full per-file option list in a variable first, then issuing
    # one PROPERTIES call per file, avoids both.
    foreach(_src ${ENGINE_SRCS} ${GAME_SRCS})
        set(_opts "-std=gnu89;-w;-x;c")
        if(_src STREQUAL "SRC/ENGINE.C")
            # Fast math for engine rendering (fixed-point safe)
            list(APPEND _opts "-ffast-math")
        endif()
        set_source_files_properties(${_src} PROPERTIES LANGUAGE C COMPILE_OPTIONS "${_opts}")
    endforeach()
    foreach(_src ${COMPAT_SRCS})
        set_source_files_properties(${_src} PROPERTIES COMPILE_OPTIONS "-std=gnu11;-Wall")
    endforeach()
    # Strip symbols in release builds (Unix/Linux)
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        target_link_options(duke3d PRIVATE -s)
    endif()
endif()

# ENGINE.C needs the ENGINE define
set_source_files_properties(SRC/ENGINE.C PROPERTIES COMPILE_DEFINITIONS ENGINE)

# Link libraries — prefer modern imported targets (SDL2 2.24+)
if(TARGET SDL2::SDL2)
    target_link_libraries(duke3d PRIVATE SDL2::SDL2)
    if(MSVC AND TARGET SDL2::SDL2main)
        target_link_libraries(duke3d PRIVATE SDL2::SDL2main)
    endif()
else()
    target_link_libraries(duke3d PRIVATE ${SDL2_LIBRARIES})
endif()
# Note: SDL2main is intentionally NOT linked for non-MSVC (MinGW/GCC) builds.
# This codebase defines a plain main() rather than SDL_main (it never includes
# SDL_main.h's main->SDL_main rename macro), so linking SDL2main.a fails with
# "undefined reference to SDL_main" — its WinMain shim expects that renamed
# symbol. MinGW-w64's own default CRT startup already calls plain main()
# correctly under -mwindows without needing SDL2main's bridge at all. This
# mirrors the MSVC branch above, which sidesteps the same bridge via
# /ENTRY:mainCRTStartup instead.

if(SDL2_mixer_FOUND)
    target_compile_definitions(duke3d PRIVATE HAVE_SDL2_MIXER)
    target_link_libraries(duke3d PRIVATE SDL2_mixer::SDL2_mixer)
endif()

if(WIN32)
    target_link_libraries(duke3d PRIVATE ws2_32 bcrypt dbghelp)
elseif(UNIX)
    target_link_libraries(duke3d PRIVATE m)
endif()

# Copy SDL2.dll next to duke3d.exe on Windows so the binary runs from the build dir.
if(WIN32)
    set(SDL2_DLL "")
    if(TARGET SDL2::SDL2)
        get_target_property(_sdl2_imported_dll SDL2::SDL2 IMPORTED_LOCATION)
        if(NOT _sdl2_imported_dll)
            get_target_property(_sdl2_imported_dll SDL2::SDL2 IMPORTED_LOCATION_RELEASE)
        endif()
        if(_sdl2_imported_dll AND _sdl2_imported_dll MATCHES "\\.dll$" AND EXISTS "${_sdl2_imported_dll}")
            set(SDL2_DLL "${_sdl2_imported_dll}")
        endif()
        unset(_sdl2_imported_dll)
    endif()
    if(NOT SDL2_DLL AND DEFINED SDL2_DIR AND SDL2_DIR)
        get_filename_component(SDL2_ROOT "${SDL2_DIR}" DIRECTORY)
        if(EXISTS "${SDL2_ROOT}/lib/x64/SDL2.dll")
            set(SDL2_DLL "${SDL2_ROOT}/lib/x64/SDL2.dll")
        endif()
    endif()

    if(SDL2_DLL AND EXISTS "${SDL2_DLL}")
        add_custom_command(TARGET duke3d POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${SDL2_DLL}" "$<TARGET_FILE_DIR:duke3d>/SDL2.dll"
            COMMENT "Copying SDL2.dll next to duke3d.exe")
    else()
        message(WARNING
            "SDL2.dll could not be located for post-build copy. "
            "duke3d.exe may fail to launch unless SDL2.dll is on PATH. "
            "Set SDL2_DIR to a folder whose parent contains lib/x64/SDL2.dll.")
    endif()
endif()

# Install
include(GNUInstallDirs)
install(TARGETS duke3d RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# Install DUKE3D.GRP if it exists
if(EXISTS "${CMAKE_SOURCE_DIR}/DUKE3D.GRP")
    install(FILES "${CMAKE_SOURCE_DIR}/DUKE3D.GRP"
            DESTINATION ${CMAKE_INSTALL_DATADIR}/duke3d)
endif()

# Install generated_assets/ if it exists
if(EXISTS "${CMAKE_SOURCE_DIR}/generated_assets")
    install(DIRECTORY "${CMAKE_SOURCE_DIR}/generated_assets"
            DESTINATION ${CMAKE_INSTALL_DATADIR}/duke3d
            FILES_MATCHING
            PATTERN "*.VOC"
            PATTERN "*.WAV"
            PATTERN "*.ART"
            PATTERN "*.MAP")
endif()
