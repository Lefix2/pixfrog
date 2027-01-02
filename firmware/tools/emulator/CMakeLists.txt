# Standalone host build of the pixfrog UI emulator (no ESP-IDF).
#
# Reuses the device's real UI sources (menu/canvas_tft/splash/font) compiled
# with the same display macros as the firmware, and replaces the hardware
# backends with SDL2 + in-RAM stubs. See README.md.
#
# Build:
#   sudo apt install libsdl2-dev
#   cd tools/emulator && cmake -B build && cmake --build build
#   ./build/pixfrog_emu                 # interactive window
#   ./build/pixfrog_emu --headless      # agent/CI, piloted via stdin
#
# -DPIXFROG_EMU_PANEL=st7789 emulates the 320x240 ST7789 layout instead of
# the default NV3007 428x142 one (CI builds and smokes both).
cmake_minimum_required(VERSION 3.16)
project(pixfrog_emu CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra)

find_package(SDL2 REQUIRED)

set(FIRMWARE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)

add_executable(pixfrog_emu
    # device UI sources, reused verbatim
    ${FIRMWARE_DIR}/components/ui/src/menu.cpp
    ${FIRMWARE_DIR}/components/ui/src/menu_common.cpp
    ${FIRMWARE_DIR}/components/ui/src/menu_screens.cpp
    ${FIRMWARE_DIR}/components/ui/src/menu_nodes.cpp
    ${FIRMWARE_DIR}/components/ui/src/menu_edit.cpp
    ${FIRMWARE_DIR}/components/ui/src/canvas_tft.cpp
    ${FIRMWARE_DIR}/components/ui/src/splash.cpp
    ${FIRMWARE_DIR}/components/ui/src/splash_anim.cpp
    ${FIRMWARE_DIR}/components/ui/src/font_data.cpp
    ${FIRMWARE_DIR}/components/ui/src/backlight.cpp
    ${FIRMWARE_DIR}/components/shield/src/line_job.cpp
    # (led_protocols: only header constexprs/enums are used — no .cpp needed)
    # emulator backends + stubs
    src/tft_sdl.cpp
    src/encoder_host.cpp
    src/config_host.cpp
    src/dmx_host.cpp
    src/fseq_host.cpp
    src/led_output_host.cpp
    src/shield_host.cpp
    src/web_host.cpp
    src/sacn_host.cpp
    src/osc_host.cpp
    src/fpp_host.cpp
    src/net_host.cpp
    src/main_emulator.cpp
)

# Mirror the firmware's Kconfig model: every TFT build defines
# CONFIG_PIXFROG_DISPLAY_TFT; the NV3007 panel choice adds its own macro.
set(PIXFROG_EMU_PANEL "nv3007" CACHE STRING "Panel layout to emulate: nv3007 or st7789")
target_compile_definitions(pixfrog_emu PRIVATE CONFIG_PIXFROG_DISPLAY_TFT PIXFROG_EMULATOR)
if(PIXFROG_EMU_PANEL STREQUAL "nv3007")
    target_compile_definitions(pixfrog_emu PRIVATE CONFIG_PIXFROG_DISPLAY_NV3007)
elseif(NOT PIXFROG_EMU_PANEL STREQUAL "st7789")
    message(FATAL_ERROR "PIXFROG_EMU_PANEL must be nv3007 or st7789 (got ${PIXFROG_EMU_PANEL})")
endif()

target_include_directories(pixfrog_emu PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/shims          # driver/i2c_master.h shim (must precede IDF)
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${FIRMWARE_DIR}/components/ui/src
    ${FIRMWARE_DIR}/components/ui/include
    ${FIRMWARE_DIR}/components/config_store/include
    ${FIRMWARE_DIR}/components/dmx_manager/include
    ${FIRMWARE_DIR}/components/fseq_player/include
    ${FIRMWARE_DIR}/components/led_output/include
    ${FIRMWARE_DIR}/components/led_protocols/include
    ${FIRMWARE_DIR}/components/web_config/include
    ${FIRMWARE_DIR}/components/sacn/include
    ${FIRMWARE_DIR}/components/shield/include
    ${FIRMWARE_DIR}/components/osc/include
    ${FIRMWARE_DIR}/components/net/include
    ${FIRMWARE_DIR}/components/fpp_sync/include
)

target_link_libraries(pixfrog_emu PRIVATE SDL2::SDL2)
