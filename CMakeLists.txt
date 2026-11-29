cmake_minimum_required(VERSION 3.15)
project(PoPClassic_PC C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W4 /fp:strict)
else()
    add_compile_options(
        -Wall
        -Wextra
        -Wno-unused-parameter
        -fno-strict-aliasing
        -Wno-unused-variable
        -Wno-unused-but-set-variable
        -Wno-unused-function
        -Wno-type-limits
        -Wno-maybe-uninitialized
    )
endif()

# Build Mode Configuration: Production (default) vs Debug
option(ENABLE_DEBUG "Enable debug logging, telemetry, profiling, and diagnostics" OFF)

if(ENABLE_DEBUG OR DEBUG OR CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_definitions(POP_DEBUG=1)
    message(STATUS "PoP Classic Build Mode: DEBUG (POP_DEBUG=1) - Logging, telemetry, and profiling enabled")
else()
    add_compile_definitions(POP_DEBUG=0)
    message(STATUS "PoP Classic Build Mode: PRODUCTION (POP_DEBUG=0) - Lean, silent, high-performance")
endif()

include_directories(
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/ppc
    ${CMAKE_SOURCE_DIR}/src/kernel
    ${CMAKE_SOURCE_DIR}/src/xam
    ${CMAKE_SOURCE_DIR}/src/gpu
    ${CMAKE_SOURCE_DIR}/src/audio
    ${CMAKE_SOURCE_DIR}/third_party/xenon_utils
    ${CMAKE_SOURCE_DIR}/third_party/simde
    ${CMAKE_SOURCE_DIR}/third_party/o1heap
    ${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32/include
    ${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32/include/SDL2
    ${CMAKE_SOURCE_DIR}/third_party/openal/include
    ${CMAKE_SOURCE_DIR}/third_party/imgui
    ${CMAKE_SOURCE_DIR}/third_party/imgui/backends
    ${CMAKE_SOURCE_DIR}/third_party/stb
    ${CMAKE_SOURCE_DIR}/third_party/lzma
)

# XEX loading and Xbox 360 ABI types (vendored from XenonRecomp's XenonUtils, with libmspack LZX, tiny-AES-c and TinySHA1)
add_library(xenon_utils STATIC
    third_party/xenon_utils/image.cpp
    third_party/xenon_utils/xex.cpp
    third_party/xenon_utils/xex_patcher.cpp
    third_party/xenon_utils/memory_mapped_file.cpp
    third_party/libmspack/lzxd.c
    third_party/tiny-AES-c/aes.c
)
target_include_directories(xenon_utils
    PUBLIC third_party/xenon_utils
    PRIVATE third_party/libmspack third_party/tiny-AES-c third_party/TinySHA1
)
target_compile_definitions(xenon_utils PRIVATE NOMINMAX)
target_compile_options(xenon_utils PRIVATE -w)

# Engine sources
set(SOURCES
    src/main.cpp
    src/config.cpp
    third_party/o1heap/o1heap.c
    src/kernel/memory.cpp
    src/kernel/heap.cpp
    src/kernel/xdm.cpp
    src/kernel/sync.cpp
    src/kernel/io.cpp
    src/kernel/thread.cpp
    src/kernel/kernel_imports.cpp
    src/xam/xam.cpp
    src/xam/xam_imports.cpp
    src/gpu/gpu.cpp
    src/gpu/gl_renderer.cpp
    src/gpu/xenos_shader.cpp
    src/audio/audio.cpp
)

# src/ppc is generated from default.xex (python tools/run_recomp.py) and is not in git. Without it only the
# launcher can be built - which is exactly what is needed first, to extract default.xex from the Xbox ROM.
if(EXISTS "${CMAKE_SOURCE_DIR}/src/ppc/ppc_func_mapping.cpp")
    set(POP_HAVE_PPC TRUE)
    list(APPEND SOURCES src/ppc/ppc_func_mapping.cpp)
    file(GLOB PPC_RECOMP_SOURCES "${CMAKE_SOURCE_DIR}/src/ppc/ppc_recomp.*.cpp")
    list(APPEND SOURCES ${PPC_RECOMP_SOURCES})
    # Optional per-subsystem override: compile only the recompiled PPC code at this -O level (e.g. 0 for bisecting).
    set(POP_PPC_OPT_LEVEL "" CACHE STRING "Override -O level for src/ppc/ppc_recomp.*.cpp only")
    # Bisecting aid: semicolon-separated globs (relative to the source dir) compiled at -O0 regardless of build type.
    set(POP_O0_GLOBS "" CACHE STRING "Globs of sources forced to -O0")
    foreach(g ${POP_O0_GLOBS})
        file(GLOB _o0 "${CMAKE_SOURCE_DIR}/${g}")
        set_source_files_properties(${_o0} PROPERTIES COMPILE_OPTIONS "-O0")
    endforeach()
    if(NOT POP_PPC_OPT_LEVEL STREQUAL "")
        set_source_files_properties(${PPC_RECOMP_SOURCES} PROPERTIES COMPILE_OPTIONS "-O${POP_PPC_OPT_LEVEL}")
    endif()
    add_executable(PoPClassic_PC ${SOURCES})
else()
    set(POP_HAVE_PPC FALSE)
    message(WARNING "src/ppc not found - skipping PoPClassic_PC (build the launcher, extract the game, "
                    "then run: python tools/run_recomp.py)")
endif()

# Platform libraries
if(WIN32)
    set(SDL2_LIB "${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32/lib/libSDL2.dll.a")
    set(OPENAL_LIB "${CMAKE_SOURCE_DIR}/third_party/openal/libs/Win64/libOpenAL32.dll.a")
    set(PLATFORM_LIBS opengl32 winmm synchronization)
elseif(UNIX AND NOT APPLE)
    find_package(SDL2 REQUIRED)
    find_package(OpenAL REQUIRED)
    set(SDL2_LIB SDL2::SDL2)
    set(OPENAL_LIB OpenAL::OpenAL)
    set(PLATFORM_LIBS GL)
endif()

if(POP_HAVE_PPC)
    target_link_libraries(PoPClassic_PC PRIVATE
        ${SDL2_LIB}
        ${OPENAL_LIB}
        xenon_utils
        ${PLATFORM_LIBS}
    )
endif()

# Launcher application
set(LAUNCHER_SOURCES
    src/launcher/launcher_main.cpp
    src/launcher/extractor.cpp
    src/launcher/stfs_extractor.cpp
    src/config.cpp
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_sdl2.cpp
    third_party/imgui/backends/imgui_impl_opengl2.cpp
)

add_executable(PoPClassic_Launcher ${LAUNCHER_SOURCES})

target_link_libraries(PoPClassic_Launcher PRIVATE
    ${SDL2_LIB}
    ${PLATFORM_LIBS}
    comdlg32
)

# Suppress console window in production builds
if(WIN32)
    if(NOT (ENABLE_DEBUG OR DEBUG OR CMAKE_BUILD_TYPE STREQUAL "Debug"))
        if(POP_HAVE_PPC)
            set_target_properties(PoPClassic_PC PROPERTIES WIN32_EXECUTABLE TRUE)
        endif()
        set_target_properties(PoPClassic_Launcher PROPERTIES WIN32_EXECUTABLE TRUE)
    endif()
endif()

if(WIN32 AND POP_HAVE_PPC)
    # Copy runtime DLLs and deploy executables directly into game/
    add_custom_command(TARGET PoPClassic_PC POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "${CMAKE_SOURCE_DIR}/game"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32/bin/SDL2.dll"
            "$<TARGET_FILE_DIR:PoPClassic_PC>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/openal/bin/Win64/soft_oal.dll"
            "$<TARGET_FILE_DIR:PoPClassic_PC>/OpenAL32.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:PoPClassic_PC>"
            "${CMAKE_SOURCE_DIR}/game/PoPClassic_PC.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32/bin/SDL2.dll"
            "${CMAKE_SOURCE_DIR}/game/SDL2.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/openal/bin/Win64/soft_oal.dll"
            "${CMAKE_SOURCE_DIR}/game/OpenAL32.dll"
    )
endif()

if(WIN32)
    # SDL2.dll is staged here too: on a fresh clone the launcher is built and run before src/ppc exists.
    add_custom_command(TARGET PoPClassic_Launcher POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "${CMAKE_SOURCE_DIR}/game"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32/bin/SDL2.dll"
            "${CMAKE_SOURCE_DIR}/game/SDL2.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:PoPClassic_Launcher>"
            "${CMAKE_SOURCE_DIR}/game/PoPClassic_Launcher.exe"
    )
endif()
