cmake_minimum_required(VERSION 3.24)
project(BO1Zombies LANGUAGES C CXX)

# Released binaries carry no build-machine paths: __FILE__ (asserts, error messages) is relative to the source tree.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        add_compile_options("/clang:-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=")
    else()
        add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=")
    endif()
endif()

set(BIN_NAME "BO1Zombies")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ----- Target architecture -----
# 32-bit x86 builds are the reference (retail layout, Ptr32<T> == T*).
# 64-bit builds (Windows x64, Linux x86_64, macOS x86_64/arm64) turn on the Ptr32 arena model,
# see src/portable/ptr32.h and docs/PORT64.md.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(BO1Z_64BIT ON)
else()
    set(BO1Z_64BIT OFF)
endif()
message(STATUS "BO1Zombies: ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}, 64-bit=${BO1Z_64BIT}")

set(SRC_DIR   "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(TL_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/tl")
set(DW_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/DemonWare")
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")

# the game: a program, or on Android a library SDL3's Java activity loads (android/)
macro(bo1z_add_target name)
    if(ANDROID)
        add_library(${name} SHARED ${ARGN})
    else()
        add_executable(${name} ${ARGN})
    endif()
endmacro()

include(cmake_files.cmake)

# Ptr32 arena (no-op on 32-bit, but always compiled so the header stays honest)
target_sources(BO1Zombies PRIVATE "${SRC_DIR}/portable/arena.cpp" "${SRC_DIR}/portable/bo1_bottom.cpp"
    "${SRC_DIR}/vr/bo1_vr.cpp" "${SRC_DIR}/vr/bo1_vr_math.cpp" "${SRC_DIR}/vr/bo1_vr_body.cpp" "${SRC_DIR}/vr/bo1_vr_game.cpp") # VR groundwork

# ----- Common Preprocessor Defines -----
# Discord Rich Presence / lobby invites: another Discord application's ID (public) in place of BOZportable's own
# (launcher_main.cpp); empty keeps that one
set(BO1_DISCORD_APP_ID "" CACHE STRING "Discord application ID for Rich Presence and lobby invites (empty: BOZportable's)")
if(BO1_DISCORD_APP_ID)
    target_compile_definitions(BO1Zombies PRIVATE BO1_DISCORD_APP_ID="${BO1_DISCORD_APP_ID}")
endif()
target_compile_definitions(BO1Zombies PUBLIC
    BO1_MP
    $<$<CONFIG:Debug>:_DEBUG>
    $<$<CONFIG:Debug>:TRACY_ENABLE>
    $<$<CONFIG:Debug>:TRACY_ON_DEMAND>
    $<$<CONFIG:Release>:NDEBUG>
)

# ----- Common Include Directories -----
target_include_directories(BO1Zombies PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${SRC_DIR}"
    "${SRC_DIR}/libs"
    "${SRC_DIR}/libs/libtomcrypt-1.17/src/headers"
    "${SRC_DIR}/libs/libtommath-1.0"
)

# ==============================================================================
# WINDOWS (MSVC x86) - Preserves upstream build behavior
# ==============================================================================
if(WIN32 AND NOT BO1Z_64BIT)
    set_source_files_properties(
        "${SRC_DIR}/physics/phys_gjk.cpp"
        PROPERTIES COMPILE_OPTIONS "/arch:IA32"
    )

    target_compile_definitions(BO1Zombies PUBLIC
        WIN32
        _CONSOLE
        _CRT_SECURE_NO_WARNINGS
        _WINSOCK_NO_DEPRECATED_NO_WARNINGS
    )

    set(DXSDK_DIR "C:/Program Files (x86)/Microsoft DirectX SDK (June 2010)" CACHE PATH "June 2010 DirectX SDK root")
    target_include_directories(BO1Zombies PUBLIC
        "${DXSDK_DIR}/Include"
        "${SRC_DIR}/libs/libvpx-1.5.0/include"
    )

    target_link_directories(BO1Zombies PUBLIC
        "${DXSDK_DIR}/Lib/x86"
        "${SRC_DIR}/libs/libvpx-1.5.0"
        "${SRC_DIR}/steam/redistributable_bin"
        "${SRC_DIR}/binklib"
        "${SRC_DIR}/nvapi"
    )

    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /MT /O2 /MP /W3 ${MSVC_WARNING_DISABLES} /permissive")
    set(CMAKE_CXX_FLAGS_DEBUG   "${CMAKE_CXX_FLAGS_DEBUG} /MTd /Od /MP /W3 ${MSVC_WARNING_DISABLES} /permissive")

    if(MSVC AND NOT MSVC_VERSION VERSION_LESS 142)
        target_link_options(BO1Zombies PRIVATE $<$<CONFIG:Debug>:/INCREMENTAL>)
        target_compile_options(BO1Zombies PRIVATE $<$<CONFIG:Debug>:/ZI>)
        set(CMAKE_CXX_FLAGS_DEBUG           "${CMAKE_CXX_FLAGS_DEBUG} /SAFESEH:NO")
        set(CMAKE_EXE_LINKER_FLAGS_DEBUG    "${CMAKE_EXE_LINKER_FLAGS_DEBUG} /SAFESEH:NO")
        set(CMAKE_SHARED_LINKER_FLAGS_DEBUG "${CMAKE_SHARED_LINKER_FLAGS_DEBUG} /SAFESEH:NO")
        set(CMAKE_MODULE_LINKER_FLAGS_DEBUG "${CMAKE_MODULE_LINKER_FLAGS_DEBUG} /SAFESEH:NO")
    endif()

    target_link_libraries(BO1Zombies PUBLIC
        steam_api.lib binkw32.lib nvapi.lib d3d9.lib ws2_32.lib
        dxguid.lib dsound.lib winmm.lib xinput.lib xapobase.lib
        dxerr.lib libvpx.lib legacy_stdio_definitions.lib
        $<$<CONFIG:Debug>:d3dx9d.lib>
        $<$<CONFIG:Release>:d3dx9.lib>
    )

    target_link_options(BO1Zombies PRIVATE /machine:x86 /DYNAMICBASE:NO /LARGEADDRESSAWARE /DEBUG)
    set_target_properties(BO1Zombies PROPERTIES
        WIN32_EXECUTABLE TRUE
        VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>"
    )

    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" BO1_SOURCE_DIR_NATIVE)
    target_compile_options(BO1Zombies PRIVATE "/d1trimfile:${BO1_SOURCE_DIR_NATIVE}")
    target_link_options(BO1Zombies PRIVATE "/PDBALTPATH:%_PDB%")


# ==============================================================================
# WINDOWS x64 (MSVC or clang-cl) - native Win32 layer + D3D9, Ptr32 arena
#   Deps (vcpkg, x64-windows-static-md): sdl3 ffmpeg[avcodec,avformat,swresample,swscale] libvpx
#   No DirectX SDK needed: d3d9.h/d3d9.lib ship with the Windows SDK; D3DX is replaced by
#   src/linux/dxshim (math + DXErr), Bink by FFmpeg, Steam/NvAPI by stubs.
# ==============================================================================
elseif(WIN32 AND BO1Z_64BIT)
    find_package(SDL3 CONFIG REQUIRED)
    find_package(FFMPEG REQUIRED)            # vcpkg's FindFFMPEG wrapper
    find_package(unofficial-libvpx CONFIG)   # vcpkg port name; falls back to pkg-config below
    if(NOT unofficial-libvpx_FOUND)
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(VPX REQUIRED IMPORTED_TARGET vpx)
        set(BO1Z_VPX PkgConfig::VPX)
    else()
        set(BO1Z_VPX unofficial::libvpx::libvpx)
    endif()

    get_target_property(ALL_SRCS BO1Zombies SOURCES)
    set(WIN64_FILTERED_SRCS "")
    foreach(src_file ${ALL_SRCS})
        # 32-bit-only binaries: binkw32, nvapi, steam_api; XAudio2 2.7 is DXSDK-only (SDL3 audio instead)
        if(src_file MATCHES "/(nvapi|binklib)/" OR src_file MATCHES "snd_driver_xaudio2" OR src_file MATCHES "win32/win_steam\\.cpp")
            continue()
        endif()
        list(APPEND WIN64_FILTERED_SRCS "${src_file}")
    endforeach()
    set_target_properties(BO1Zombies PROPERTIES SOURCES "${WIN64_FILTERED_SRCS}")

    target_sources(BO1Zombies PRIVATE
        "${SRC_DIR}/linux/lin_audio.cpp"
        "${SRC_DIR}/linux/lin_bink.cpp"
        "${SRC_DIR}/linux/lin_lobby.cpp"
        "${SRC_DIR}/linux/lin_overlay.cpp"
        "${SRC_DIR}/linux/lin_stubs.cpp"
        "${SRC_DIR}/theater_yt.cpp"
        "${SRC_DIR}/win32/win_sdl_gamepad.cpp"
        "${SRC_DIR}/gfx_d3d/rb_padglyphs.cpp"
        "${SRC_DIR}/gfx_d3d/r_vulkan.cpp"
        "${SRC_DIR}/gfx_d3d/r_dxvk_upscale.cpp"
        "${SRC_DIR}/gfx_d3d/r_vulkan_sm3.cpp"
        "${IMGUI_DIR}/imgui.cpp"
        "${IMGUI_DIR}/imgui_draw.cpp"
        "${IMGUI_DIR}/imgui_tables.cpp"
        "${IMGUI_DIR}/imgui_widgets.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_dx9.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp"          # launcher
        "${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp"  # launcher
    )

    find_package(Vulkan QUIET)
    if(Vulkan_FOUND)
        message(STATUS "BO1Zombies: Experimental Vulkan backend enabled (${Vulkan_LIBRARIES})")
        target_compile_definitions(BO1Zombies PUBLIC BO1Z_HAS_VULKAN=1)
        target_sources(BO1Zombies PRIVATE "${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp")
        # r_backend native: Direct3D 9 implemented on Vulkan 1.3 in the game itself (src/vulkan), no DXVK
        if(DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Lib/shaderc_shared.lib")
            target_compile_definitions(BO1Zombies PUBLIC BO1Z_HAS_NATIVE_VK=1)
            target_sources(BO1Zombies PRIVATE
                "${SRC_DIR}/vulkan/vk_context.cpp"
                "${SRC_DIR}/vulkan/vk_objects.cpp"
                "${SRC_DIR}/vulkan/vk_device.cpp"
                "${SRC_DIR}/vulkan/vk_draw.cpp"
                "${SRC_DIR}/vulkan/vk_shader.cpp"
                "${SRC_DIR}/vulkan/vk_d3d9.cpp")
            set_source_files_properties(
                "${SRC_DIR}/vulkan/vk_context.cpp" "${SRC_DIR}/vulkan/vk_objects.cpp" "${SRC_DIR}/vulkan/vk_device.cpp"
                "${SRC_DIR}/vulkan/vk_draw.cpp" "${SRC_DIR}/vulkan/vk_shader.cpp" "${SRC_DIR}/vulkan/vk_d3d9.cpp"
                PROPERTIES COMPILE_DEFINITIONS "VK_USE_PLATFORM_WIN32_KHR;NOMINMAX")
        endif()
        target_include_directories(BO1Zombies PRIVATE ${Vulkan_INCLUDE_DIRS})
        target_link_libraries(BO1Zombies PUBLIC ${Vulkan_LIBRARIES})
        if(DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Lib/shaderc_shared.lib")
            target_link_libraries(BO1Zombies PUBLIC "$ENV{VULKAN_SDK}/Lib/shaderc_shared.lib")
            if(EXISTS "$ENV{VULKAN_SDK}/Bin/shaderc_shared.dll")
                add_custom_command(TARGET BO1Zombies POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$ENV{VULKAN_SDK}/Bin/shaderc_shared.dll"
                    "$<TARGET_FILE_DIR:BO1Zombies>/shaderc_shared.dll"
                    COMMENT "Copying shaderc_shared.dll for Vulkan SPIR-V shader compiler"
                )
            endif()
        endif()
        # the game's Vulkan layer for the DXVK renderer (adds XeSS's device features to DXVK's device)
        add_library(bo1z_vklayer SHARED "${SRC_DIR}/win32/bo1z_vklayer.cpp")
        target_include_directories(bo1z_vklayer PRIVATE ${Vulkan_INCLUDE_DIRS})
        add_dependencies(BO1Zombies bo1z_vklayer)
        if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/xess/lib/libxess.lib")
            message(STATUS "BO1Zombies: Intel XeSS Vulkan SDK enabled")
            target_compile_definitions(BO1Zombies PUBLIC BO1Z_HAS_XESS=1)
            target_include_directories(BO1Zombies PRIVATE "${CMAKE_SOURCE_DIR}/third_party/xess/inc" "${CMAKE_SOURCE_DIR}/third_party/xess/inc/xess")
            target_link_libraries(BO1Zombies PUBLIC "${CMAKE_SOURCE_DIR}/third_party/xess/lib/libxess.lib")
            if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/xess/bin/libxess.dll")
                add_custom_command(TARGET BO1Zombies POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_SOURCE_DIR}/third_party/xess/bin/libxess.dll"
                    "$<TARGET_FILE_DIR:BO1Zombies>/libxess.dll"
                    COMMENT "Copying libxess.dll for Intel XeSS"
                )
            endif()
        endif()
    endif()

    target_compile_definitions(BO1Zombies PUBLIC
        WIN32 _WIN64 _CONSOLE NOMINMAX
        _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS
        BO1Z_NO_BINKW32 BO1Z_NO_STEAM BO1Z_NO_NVAPI
        STEAM_API_NODLL __RADINEXE__
    )
    target_include_directories(BO1Zombies BEFORE PUBLIC
        "${SRC_DIR}/linux/dxshim"     # d3dx9.h / dxerr.h replacements
    )
    target_include_directories(BO1Zombies PRIVATE "${IMGUI_DIR}" "${IMGUI_DIR}/backends")

    if(MSVC)
        # Force-include the arena prefix after <windows.h> so engine VirtualAlloc lands in the Ptr32 arena.
        target_compile_options(BO1Zombies PRIVATE
            "/FI${SRC_DIR}/portable/win64_prefix.h"
            /MP /W3 /permissive /bigobj /Zc:__cplusplus
            $<$<COMPILE_LANGUAGE:CXX>:-Wno-microsoft -Wno-invalid-offsetof -Wno-c++11-narrowing -Wno-parentheses -Werror=pointer-to-int-cast -Werror=class-varargs>
            $<$<COMPILE_LANGUAGE:C>:-Wno-implicit-function-declaration -Wno-incompatible-function-pointer-types -Wno-incompatible-pointer-types>
        )
        set_property(TARGET BO1Zombies PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        # the debug-symbols file by its name only (not the build folder's path, which names the build machine's user)
        target_link_options(BO1Zombies PRIVATE /DEBUG /LARGEADDRESSAWARE "/PDBALTPATH:%_PDB%")
    endif()

    target_link_libraries(BO1Zombies PUBLIC
        SDL3::SDL3 ${FFMPEG_LIBRARIES} ${BO1Z_VPX}
        d3d9.lib dxguid.lib ws2_32.lib winmm.lib xinput.lib dsound.lib
    )
    target_include_directories(BO1Zombies PRIVATE ${FFMPEG_INCLUDE_DIRS})
    set_target_properties(BO1Zombies PROPERTIES
        WIN32_EXECUTABLE TRUE
        VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>"
    )
    # the exe's icon (resource 1: also the game window's, win_main.cpp Win_RegisterClass)
    enable_language(RC)
    target_sources(BO1Zombies PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/res/bozportable.rc")

# ==============================================================================
# POSIX: Linux (i686 / x86_64) and macOS (x86_64 / arm64)
#   Clang + SDL3 + DXVK-Native (D3D9 -> Vulkan; MoltenVK -> Metal on macOS) + FFmpeg + Dear ImGui
# ==============================================================================
elseif(UNIX)
    find_package(Threads REQUIRED)
    if(ANDROID)
        # Android (android/, arm64): FFmpeg, libvpx and shaderc from vcpkg (arm64-android), SDL3 from its source at the
        # tag whose Java activity android/ carries, DXVK's Direct3D 9 headers only (the renderer is the game's own
        # Vulkan one: no DXVK library)
        include(FetchContent)
        set(SDL_SHARED ON CACHE BOOL "" FORCE)
        set(SDL_STATIC OFF CACHE BOOL "" FORCE)
        set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git GIT_TAG release-3.4.20
                             GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(SDL3)
        # DXVK-Native's headers: its own (include/native/windows) and the Direct3D ones, a submodule
        # (include/native/directx, mingw-directx-headers); the NDK has the Vulkan headers
        FetchContent_Declare(dxvk_headers GIT_REPOSITORY https://github.com/doitsujin/dxvk.git GIT_TAG v2.6.1
                             GIT_SHALLOW TRUE GIT_SUBMODULES "include/native/directx" SOURCE_SUBDIR no-build)
        FetchContent_MakeAvailable(dxvk_headers)
        set(DXVK_ROOT "${dxvk_headers_SOURCE_DIR}")
        # a Windows host: vcpkg's own pkgconf, never one from an MSYS2 / devkitPro on PATH (it turns C:\... into \...)
        if(CMAKE_HOST_WIN32 AND DEFINED VCPKG_INSTALLED_DIR
           AND EXISTS "${VCPKG_INSTALLED_DIR}/${VCPKG_HOST_TRIPLET}/tools/pkgconf/pkgconf.exe")
            set(PKG_CONFIG_EXECUTABLE "${VCPKG_INSTALLED_DIR}/${VCPKG_HOST_TRIPLET}/tools/pkgconf/pkgconf.exe"
                CACHE FILEPATH "pkg-config" FORCE)
        endif()
        find_package(FFMPEG REQUIRED)            # vcpkg's FindFFMPEG wrapper
        find_package(unofficial-libvpx CONFIG REQUIRED)
        find_package(unofficial-shaderc CONFIG REQUIRED)
        add_library(bo1z_ffmpeg INTERFACE)
        target_include_directories(bo1z_ffmpeg INTERFACE ${FFMPEG_INCLUDE_DIRS})
        target_link_libraries(bo1z_ffmpeg INTERFACE ${FFMPEG_LIBRARIES})
        add_library(PkgConfig::FFMPEG ALIAS bo1z_ffmpeg)
        add_library(PkgConfig::VPX ALIAS unofficial::libvpx::libvpx)
    else()
        find_package(PkgConfig REQUIRED)
        find_package(SDL3 REQUIRED)
        pkg_check_modules(VPX REQUIRED IMPORTED_TARGET vpx)
        pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
            libavformat
            libavcodec
            libavutil
            libswscale
            libswresample
        )
    endif()

    if(BO1Z_64BIT)
        set(_dxvk_default "/usr/local/dxvk-native")
    else()
        set(_dxvk_default "/usr/local/dxvk-native-i686")
    endif()
    set(DXVK_ROOT "${_dxvk_default}" CACHE PATH "DXVK-Native install root (include/native, lib)")

    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64" OR CMAKE_OSX_ARCHITECTURES MATCHES "arm64")
        set(BO1Z_ARM64 ON)
    endif()
    # DXVK-Native (the Direct3D 9 fallback renderer): built for x86 Linux; Linux arm64 (the Steam Frame) goes without, as
    # Android does, and needs only DXVK's headers (DXVK_ROOT)
    if(BO1Z_ARM64 AND NOT APPLE)
        set(_bo1z_dxvk_default OFF)
    else()
        set(_bo1z_dxvk_default ON)
    endif()
    option(BO1Z_DXVK "Link DXVK-Native (the Direct3D 9 fallback renderer)" ${_bo1z_dxvk_default})

    # Strip Windows-only source files added by cmake_files.cmake
    get_target_property(ALL_SRCS BO1Zombies SOURCES)
    set(LINUX_FILTERED_SRCS "")
    foreach(src_file ${ALL_SRCS})
        if(src_file MATCHES "/(win32|nvapi|binklib)/" OR src_file MATCHES "snd_driver_xaudio2")
            continue()
        endif()
        list(APPEND LINUX_FILTERED_SRCS "${src_file}")
    endforeach()
    set_target_properties(BO1Zombies PROPERTIES SOURCES "${LINUX_FILTERED_SRCS}")

    # Add Linux platform layer, FFmpeg Bink, SDL3 Audio, Lobby/Relay, and Dear ImGui
    target_sources(BO1Zombies PRIVATE
        "${SRC_DIR}/linux/lin_main.cpp"
        "${SRC_DIR}/linux/lin_fs.cpp"
        "${SRC_DIR}/linux/lin_input.cpp"
        "${SRC_DIR}/linux/lin_net.cpp"
        "${SRC_DIR}/linux/lin_sys.cpp"
        "${SRC_DIR}/linux/lin_audio.cpp"
        "${SRC_DIR}/linux/lin_bink.cpp"
        "${SRC_DIR}/linux/lin_lobby.cpp"
        "${SRC_DIR}/linux/lin_overlay.cpp"
        "${SRC_DIR}/linux/lin_stubs.cpp"
        "${SRC_DIR}/theater_yt.cpp"
        "${SRC_DIR}/linux/lin_gamepad.cpp"
        "${SRC_DIR}/linux/lin_crash.cpp"
        "${SRC_DIR}/linux/lin_sampleprof.cpp"
        "${SRC_DIR}/linux/lin_macos.cpp"
        "${SRC_DIR}/win32/win_gamepad.cpp"       # shared controller code (SDL3 backed), see lin_gamepad.cpp
        "${SRC_DIR}/win32/win_sdl_gamepad.cpp"
        "${SRC_DIR}/gfx_d3d/rb_padglyphs.cpp"
        "${SRC_DIR}/win32/win_stream.cpp"
        "${IMGUI_DIR}/imgui.cpp"
        "${IMGUI_DIR}/imgui_draw.cpp"
        "${IMGUI_DIR}/imgui_tables.cpp"
        "${IMGUI_DIR}/imgui_widgets.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_dx9.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp"  # launcher
    )

    if(NOT BO1Z_64BIT)
        # retail GJK relies on x87 precision; only reproducible on i686
        set_source_files_properties(
            "${SRC_DIR}/physics/phys_gjk.cpp"
            PROPERTIES COMPILE_OPTIONS "-mfpmath=387;-mno-sse"
        )
    endif()

    target_compile_definitions(BO1Zombies PUBLIC
        __LINUX__          # historical name for "POSIX platform layer"; also set on macOS
        DXVK_NATIVE
        NOMINMAX
        $<$<BOOL:${APPLE}>:BO1Z_MACOS>
    )
    if(BO1Z_ARM64)
        # plain char is signed on x86 (and on Apple's ARM64), unsigned on Linux / Android ARM64: the engine relies on it
        # being signed (font glyph offsets, network message decoding...)
        if(NOT APPLE)
            target_compile_options(BO1Zombies PRIVATE -fsigned-char)
        endif()
        # sse2neon (x86 SSE intrinsics on ARM NEON): tools/macos/build_local.sh puts it in third_party/sse2neon; builds
        # that don't run it (Android through Gradle / Android Studio) download the same release into the build folder
        set(BO1Z_SSE2NEON_TAG v1.9.1)   # as tools/macos/build_local.sh
        set(BO1Z_SSE2NEON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sse2neon")
        if(NOT EXISTS "${BO1Z_SSE2NEON_DIR}/sse2neon.h")
            set(BO1Z_SSE2NEON_DIR "${CMAKE_BINARY_DIR}/sse2neon")
            if(NOT EXISTS "${BO1Z_SSE2NEON_DIR}/sse2neon.h")
                file(DOWNLOAD "https://raw.githubusercontent.com/DLTcollab/sse2neon/${BO1Z_SSE2NEON_TAG}/sse2neon.h"
                     "${BO1Z_SSE2NEON_DIR}/sse2neon.h" STATUS _s2n_status TLS_VERIFY ON)
                list(GET _s2n_status 0 _s2n_code)
                if(NOT _s2n_code EQUAL 0)
                    file(REMOVE "${BO1Z_SSE2NEON_DIR}/sse2neon.h")
                    message(FATAL_ERROR "sse2neon ${BO1Z_SSE2NEON_TAG}: download failed (${_s2n_status})")
                endif()
            endif()
        endif()
        target_include_directories(BO1Zombies BEFORE PUBLIC "${BO1Z_SSE2NEON_DIR}" "${SRC_DIR}/linux/arm64shim")
    endif()

    if(APPLE)
        target_include_directories(BO1Zombies BEFORE PUBLIC "${SRC_DIR}/linux/macshim")
        # native Metal renderer (BO1_RENDERER=metal selects it at run time; DXVK stays the default)
        enable_language(OBJCXX)
        set(BO1Z_METAL_SOURCES
            "${SRC_DIR}/metal/mtl_d3d9.mm"
            "${SRC_DIR}/metal/mtl_objects.mm"
            "${SRC_DIR}/metal/mtl_device.mm"
            "${SRC_DIR}/metal/mtl_render.mm"
            "${SRC_DIR}/metal/mtl_draw.mm"
            "${SRC_DIR}/metal/mtl_shader.cpp"
        )
        set_source_files_properties("${SRC_DIR}/metal/mtl_shader.cpp" PROPERTIES LANGUAGE OBJCXX)
        target_sources(BO1Zombies PRIVATE ${BO1Z_METAL_SOURCES} "${SRC_DIR}/portable/mac_activation.mm")
        set_source_files_properties("${SRC_DIR}/portable/mac_activation.mm" PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        set_source_files_properties(${BO1Z_METAL_SOURCES} PROPERTIES
            COMPILE_OPTIONS "-fobjc-arc;-std=c++17;-Wno-unused-parameter")
        target_compile_definitions(BO1Zombies PUBLIC BO1Z_METAL)
    endif()
    target_include_directories(BO1Zombies BEFORE PUBLIC "${SRC_DIR}/linux/posixshim")
    target_include_directories(BO1Zombies BEFORE PUBLIC
        "${SRC_DIR}/linux/dxshim"
        "${DXVK_ROOT}/include/native/directx"
        "${DXVK_ROOT}/include/native/windows"
        "${SRC_DIR}/linux"
    )

    target_include_directories(BO1Zombies PRIVATE
        "${IMGUI_DIR}"
        "${IMGUI_DIR}/backends"
    )

    if(BO1Z_64BIT)
        set(BO1Z_ARCH_FLAGS "")
        if(NOT BO1Z_ARM64)
            list(APPEND BO1Z_ARCH_FLAGS -msse2)
        endif()
        # Ptr32 safety nets: pointer truncation and Ptr32-through-varargs are hard errors.
        list(APPEND BO1Z_ARCH_FLAGS -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast -Werror=class-varargs)
    else()
        set(BO1Z_ARCH_FLAGS -m32 -mmmx -msse -msse2 -mstackrealign)
    endif()

    target_compile_options(BO1Zombies PRIVATE
        ${BO1Z_ARCH_FLAGS}
        -fno-strict-aliasing
        -fms-extensions
        $<$<COMPILE_LANGUAGE:CXX>:-fpermissive>
        $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
        $<$<COMPILE_LANGUAGE:CXX>:-include>
        $<$<COMPILE_LANGUAGE:CXX>:${SRC_DIR}/linux/compat.h>
        $<$<COMPILE_LANGUAGE:C>:-Wno-implicit-function-declaration>
        $<$<COMPILE_LANGUAGE:C>:-Wno-incompatible-function-pointer-types>
        -Wno-microsoft
        -Wno-unknown-pragmas
        -Wno-invalid-offsetof
        -Wno-deprecated-declarations
        -Wno-write-strings
        -Wno-c++11-narrowing
        -Wno-parentheses               # Apple clang 21 makes some decompiled comparisons errors
        -Wno-error=parentheses
    )

    target_link_directories(BO1Zombies PUBLIC
        "${DXVK_ROOT}/lib"
        "${DXVK_ROOT}/lib32"
    )

    if(APPLE)
        find_library(BO1Z_VPX_STATIC NAMES libvpx.a PATHS /opt/homebrew/opt/libvpx/lib /usr/local/opt/libvpx/lib NO_DEFAULT_PATH)
        if(BO1Z_VPX_STATIC)
            target_include_directories(BO1Zombies PRIVATE ${VPX_INCLUDE_DIRS})
            set(BO1Z_VPX_TARGET "${BO1Z_VPX_STATIC}")
        else()
            set(BO1Z_VPX_TARGET PkgConfig::VPX)
        endif()
        # Portable .app-less folder: libs sit next to the binary (libdxvk_d3d9.dylib, libMoltenVK.dylib, SDL3).
        target_link_options(BO1Zombies PRIVATE -Wl,-export_dynamic) # names in crash backtraces
        # no rpaths here: tools/macos (dylibbundler) adds @executable_path/ when it bundles the libraries; a second
        # copy is a fatal 'duplicate LC_RPATH' for newer dyld # function names in crash backtraces
        target_link_libraries(BO1Zombies PUBLIC
            dxvk_d3d9 SDL3::SDL3 ${BO1Z_VPX_TARGET} PkgConfig::FFMPEG Threads::Threads
            "-framework CoreFoundation" "-framework Foundation" "-framework AppKit" "-framework Metal" "-framework MetalFX" "-framework QuartzCore" "-framework IOKit"
        )
    elseif(ANDROID)
        # the game's own Vulkan renderer (the NDK's libvulkan, shaderc from vcpkg); Android's own pieces in src/android
        target_compile_definitions(BO1Zombies PUBLIC BO1Z_HAS_NATIVE_VK=1 BO1Z_ANDROID)
        target_sources(BO1Zombies PRIVATE
            "${SRC_DIR}/vulkan/vk_context.cpp"
            "${SRC_DIR}/vulkan/vk_objects.cpp"
            "${SRC_DIR}/vulkan/vk_device.cpp"
            "${SRC_DIR}/vulkan/vk_draw.cpp"
            "${SRC_DIR}/vulkan/vk_shader.cpp"
            "${SRC_DIR}/vulkan/vk_d3d9.cpp"
            "${SRC_DIR}/android/and_sys.cpp"
            "${SRC_DIR}/android/and_vk.cpp"
            "${SRC_DIR}/android/and_companion.cpp"
            "${SRC_DIR}/android/and_youtube.cpp")
        target_link_libraries(BO1Zombies PUBLIC
            SDL3::SDL3 PkgConfig::VPX PkgConfig::FFMPEG unofficial::shaderc::shaderc Threads::Threads
            vulkan android log m dl)
        target_link_options(BO1Zombies PRIVATE -Wl,--export-dynamic -Wl,-z,max-page-size=16384)
    else()
        if(NOT BO1Z_64BIT)
            target_link_options(BO1Zombies PRIVATE -m32)
        endif()
        target_link_options(BO1Zombies PRIVATE
            -Wl,-rpath,$ORIGIN
            -Wl,-rpath,$ORIGIN/lib
        )
        # only the run paths above: not the build machine's library folders CMake would add (they name its user)
        set_target_properties(BO1Zombies PROPERTIES SKIP_BUILD_RPATH ON)
        if(BO1Z_DXVK)
            target_link_options(BO1Zombies PRIVATE -Wl,-rpath,${DXVK_ROOT}/lib -Wl,-rpath,${DXVK_ROOT}/lib32)
            target_link_libraries(BO1Zombies PUBLIC dxvk_d3d9)
        else()
            # no DXVK-Native (Linux arm64: the Steam Frame): its entry points stubbed, the game's own Vulkan renderer only
            target_compile_definitions(BO1Zombies PUBLIC BO1Z_NO_DXVK=1)
            target_sources(BO1Zombies PRIVATE "${SRC_DIR}/linux/lin_nodxvk.cpp")
        endif()
        target_link_libraries(BO1Zombies PUBLIC
            SDL3::SDL3 PkgConfig::VPX PkgConfig::FFMPEG Threads::Threads atomic dl m
        )
        # r_backend native: the game's own Vulkan renderer (src/vulkan, as on Windows), when the Vulkan and shaderc
        # development packages are installed (Debian / Ubuntu: libvulkan-dev, libshaderc-dev); DXVK-Native otherwise
        find_package(Vulkan QUIET)
        pkg_check_modules(SHADERC QUIET IMPORTED_TARGET shaderc)
        if(Vulkan_FOUND AND SHADERC_FOUND)
            message(STATUS "BO1Zombies: native Vulkan renderer enabled")
            target_compile_definitions(BO1Zombies PUBLIC BO1Z_HAS_NATIVE_VK=1)
            target_sources(BO1Zombies PRIVATE
                "${SRC_DIR}/vulkan/vk_context.cpp"
                "${SRC_DIR}/vulkan/vk_objects.cpp"
                "${SRC_DIR}/vulkan/vk_device.cpp"
                "${SRC_DIR}/vulkan/vk_draw.cpp"
                "${SRC_DIR}/vulkan/vk_shader.cpp"
                "${SRC_DIR}/vulkan/vk_d3d9.cpp")
            target_link_libraries(BO1Zombies PUBLIC Vulkan::Vulkan PkgConfig::SHADERC)
            # VR (OpenXR): the Khronos headers in third_party/openxr; the device's own loader is loaded at run time
            target_compile_definitions(BO1Zombies PUBLIC BO1Z_HAS_OPENXR=1)
            target_include_directories(BO1Zombies PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openxr/include")
            target_sources(BO1Zombies PRIVATE "${SRC_DIR}/vr/bo1_xr.cpp")
        else()
            message(STATUS "BO1Zombies: native Vulkan renderer off (needs libvulkan-dev and libshaderc-dev)")
        endif()
    endif()
endif()

# ----- Data & Mods Copy -----
add_custom_target(copy_mods ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/mods" "${CMAKE_BINARY_DIR}/$<CONFIG>/mods"
    COMMENT "Copying mods/ to the run folder"
)
add_custom_target(copy_base_data ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/data/main" "${CMAKE_BINARY_DIR}/$<CONFIG>/main"
    COMMENT "Copying data/main/ to the run folder"
)