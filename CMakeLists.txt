cmake_minimum_required(VERSION 3.21)
project(openwire LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------- core

add_library(owcore STATIC src/server.cpp)

target_include_directories(owcore PUBLIC src)

# Opus: vcpkg install opus:x64-windows  ->  cmake -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake
find_package(Opus CONFIG QUIET)
if (TARGET Opus::opus)
    target_link_libraries(owcore PUBLIC Opus::opus)
else()
    find_library(OPUS_LIBRARY NAMES opus REQUIRED)
    find_path(OPUS_INCLUDE_DIR opus/opus.h REQUIRED)
    target_include_directories(owcore PUBLIC ${OPUS_INCLUDE_DIR})
    target_link_libraries(owcore PUBLIC ${OPUS_LIBRARY})
endif()

target_link_libraries(owcore PUBLIC ws2_32 ole32 uuid winmm avrt)

# ---------------------------------------------------------------- console

add_executable(openwire src/main.cpp)
target_link_libraries(openwire PRIVATE owcore)

# ---------------------------------------------------------------- control panel

add_executable(openwire-gui WIN32 src/gui.cpp res/openwire.rc)
target_link_libraries(openwire-gui PRIVATE owcore gdiplus shell32 comctl32 dwmapi iphlpapi)

# ---------------------------------------------------------------- flags

foreach(tgt openwire openwire-gui)
    target_compile_definitions(${tgt} PRIVATE UNICODE _UNICODE)

    if (MSVC)
        target_compile_options(${tgt} PRIVATE /W4 /permissive-)
    else()
        target_compile_options(${tgt} PRIVATE -Wall -Wextra)
    endif()

    if (MINGW)
        # Self-contained exe: no libstdc++/libgcc/libwinpthread DLL hunt at runtime.
        target_link_options(${tgt} PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endforeach()

if (MINGW)
    # wWinMain lives in the wide-char startup object; without this the linker
    # looks for ANSI WinMain and fails.
    target_link_options(openwire-gui PRIVATE -municode)
endif()
