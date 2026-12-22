# Crashes on purpose in Espressif's emulator, to see that firmware/main/crash.c says why: see run.sh.
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../firmware/components/canary_core")
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(crash-rig)
