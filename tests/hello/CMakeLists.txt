# Wii U hello-world: proves the toolchain, Cemu and the console all work before any game code exists.
# Configure with devkitPro's wrapper: portlibs/wiiu/bin/powerpc-eabi-cmake
# Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
cmake_minimum_required(VERSION 3.13)
project(zlau_hello C)
add_executable(zlau_hello main.c)
target_compile_options(zlau_hello PRIVATE -O2 -Wall -Wextra -ffp-contract=off)
target_link_libraries(zlau_hello wut)
wut_create_rpx(zlau_hello)
wut_create_wuhb(zlau_hello NAME "ZLAU hello" SHORTNAME "ZLAU hello" AUTHOR "ZLAU")
