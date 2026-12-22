cmake_minimum_required(VERSION 3.16)
project(canary_host C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(CORE ${CMAKE_CURRENT_SOURCE_DIR}/../firmware/components/canary_core)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/../firmware/version.txt CN_VERSION)
string(STRIP "${CN_VERSION}" CN_VERSION)

file(GLOB CORE_SRC ${CORE}/src/*.c)
add_library(canary_core STATIC ${CORE_SRC} third_party/cJSON/cJSON.c)
target_include_directories(canary_core PUBLIC ${CORE}/include third_party/cJSON)
target_compile_definitions(canary_core PUBLIC CN_FW_VERSION="${CN_VERSION}" _GNU_SOURCE CJSON_NESTING_LIMIT=24) # as on the device
target_compile_options(canary_core PRIVATE -Wall -Wextra -Wshadow -Wno-unused-parameter)
set_source_files_properties(third_party/cJSON/cJSON.c PROPERTIES COMPILE_OPTIONS "-w")
target_link_libraries(canary_core PUBLIC m)

# Shared pieces of the simulator: a modelled car on a fake CAN bus.
add_library(canary_sim STATIC sim/simcar.c sim/simelm.c sim/host_platform.c sim/host_api.c)
target_include_directories(canary_sim PUBLIC sim)
target_compile_options(canary_sim PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(canary_sim PUBLIC canary_core pthread)

add_executable(canary-sim sim/main.c sim/http_server.c sim/link_server.c)
target_compile_options(canary-sim PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(canary-sim PRIVATE canary_sim)

# The simulated car behind a simulated OBD dongle on a TCP port, for the phone apps.
add_executable(canary-elm sim/elmd.c)
target_compile_options(canary-elm PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(canary-elm PRIVATE canary_sim)

# Runs a profile's checks over a recorded drive: canary-replay LOG.cnl [--profile ID] [--alias NEW=OLD]...
add_executable(canary-replay sim/replay.c)
target_compile_options(canary-replay PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(canary-replay PRIVATE canary_sim)

enable_testing()
add_executable(canary-tests tests/test_main.c)
target_compile_options(canary-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(canary-tests PRIVATE REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(canary-tests PRIVATE canary_sim)
add_test(NAME core COMMAND canary-tests)

# Months of use in virtual time: canary-soak [days]. Linux only (it reads glibc heap figures and /proc).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(canary-soak tests/soak.c)
  target_compile_options(canary-soak PRIVATE -Wall -Wextra -Wno-unused-parameter)
  target_compile_definitions(canary-soak PRIVATE PROFILES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../profiles")
  target_link_libraries(canary-soak PRIVATE canary_sim)
endif()

# Fuzzing (clang only): cmake -S host -B build-fuzz -G Ninja -DCMAKE_C_COMPILER=clang -DCANARY_FUZZ=ON
option(CANARY_FUZZ "Build libFuzzer harnesses" OFF)
if(CANARY_FUZZ)
  set(FZ_FLAGS -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined -g -O1)
  target_compile_options(canary_core PRIVATE ${FZ_FLAGS})
  target_compile_options(canary_sim PRIVATE ${FZ_FLAGS})
  set(FZ_PROFILES "${CMAKE_CURRENT_SOURCE_DIR}/../profiles")
  foreach(t expr bytes isotp profile config elm)
    add_executable(fuzz_${t} fuzz/fuzz_${t}.c)
    target_compile_options(fuzz_${t} PRIVATE -fsanitize=fuzzer,address,undefined -g -O1)
    target_link_options(fuzz_${t} PRIVATE -fsanitize=fuzzer,address,undefined)
    target_compile_definitions(fuzz_${t} PRIVATE PROFILES_DIR="${FZ_PROFILES}")
    target_link_libraries(fuzz_${t} PRIVATE canary_core)
  endforeach()
  foreach(m API SYNC TRIPS LINK)
    string(TOLOWER ${m} lm)
    add_executable(fuzz_${lm} fuzz/fuzz_engine.c)
    target_compile_options(fuzz_${lm} PRIVATE -fsanitize=fuzzer,address,undefined -g -O1)
    target_link_options(fuzz_${lm} PRIVATE -fsanitize=fuzzer,address,undefined)
    target_compile_definitions(fuzz_${lm} PRIVATE FZ_${m} PROFILES_DIR="${FZ_PROFILES}")
    target_link_libraries(fuzz_${lm} PRIVATE canary_sim)
  endforeach()
endif()
