cmake_minimum_required(VERSION 3.16)
project(minhook C)
add_library(minhook STATIC
    src/buffer.c
    src/hook.c
    src/trampoline.c
    src/hde/hde32.c)
target_include_directories(minhook PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_definitions(minhook PRIVATE WIN32_LEAN_AND_MEAN)
# Inherit the parent's configuration-specific static MSVC runtime.
