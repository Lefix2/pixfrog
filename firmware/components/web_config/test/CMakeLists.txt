# Host-side tests of the web UI's drawing engine (engine/engine.cpp), natively.
# Build with:
#   cd components/web_config/test && cmake -B build && cmake --build build && ./build/test_engine
cmake_minimum_required(VERSION 3.16)
project(test_engine CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wpedantic -Werror -fno-exceptions -fno-rtti)

add_executable(test_engine test_engine.cpp)
target_include_directories(test_engine PRIVATE
    ../../config_store/include
    ../../dmx_manager/include
    ../../dmx_manager/src
    ../../led_protocols/include
)
