cmake_minimum_required(VERSION 3.20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(fo2mp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "FlatOut 2 is 32-bit (Win32/x86). Configure CMake with -A Win32.")
endif()

add_subdirectory(third_party/minhook)

add_library(winmm SHARED
    src/bot_manager.cpp
    src/bot_manager.h
    src/dllmain.cpp
    src/logger.cpp
    src/logger.h
    src/steam_bridge.cpp
    src/steam_bridge.h
    src/update_checker.cpp
    src/update_checker.h
    src/winmm_proxy.cpp
    src/winmm_proxy.h
    src/winmm_proxy.def
    src/winsock_hook.cpp
    src/winsock_hook.h
)

target_include_directories(winmm PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/sdk/public
)

target_compile_definitions(winmm PRIVATE
    _CRT_SECURE_NO_WARNINGS
    NOMINMAX
)

target_compile_options(winmm PRIVATE
    /utf-8
)

target_link_libraries(winmm PRIVATE
    minhook
    ws2_32
    winhttp
)

set_target_properties(winmm PROPERTIES
    OUTPUT_NAME "winmm"
    PREFIX ""
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
