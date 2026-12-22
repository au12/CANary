# The engine at work in Espressif's emulator with as little internal memory as in the car: see run.sh.
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../firmware/components")
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(COMPILE_DEFINITIONS "CJSON_NESTING_LIMIT=24" APPEND)
project(memory-rig)
