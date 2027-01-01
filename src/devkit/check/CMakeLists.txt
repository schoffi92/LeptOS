# A CMake project the devkit check builds with cmake/leptos.cmake: a
# program on FreeType and SDL 2, found through pkg-config.
cmake_minimum_required(VERSION 3.13)
project(cmakecheck C)

if(NOT LEPTOS)
    message(FATAL_ERROR "not the LeptOS toolchain")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET freetype2 sdl2)

add_executable(cmakecheck cmakecheck.c)
target_link_libraries(cmakecheck PkgConfig::DEPS)
