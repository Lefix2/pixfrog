# IDF-shim harness: the real firmware sources (not copies of their logic)
# compiled against tests/shims — fake clock, in-memory NVS, single-threaded
# FreeRTOS. One executable per component keeps their static state apart.
set(SHIMS ${CMAKE_CURRENT_SOURCE_DIR}/../shims)
add_library(idf_shims STATIC ${SHIMS}/src/shims.cpp ${SHIMS}/src/net.cpp ${SHIMS}/src/system.cpp
    ${SHIMS}/src/http.cpp ${SHIMS}/src/services.cpp ${SHIMS}/src/vfs.cpp
    ${SHIMS}/src/output.cpp ${SHIMS}/src/lcd.cpp
    ${SHIMS}/src/ui_hw.cpp ${SHIMS}/src/boot.cpp ${SHIMS}/src/i2s.cpp)
target_include_directories(idf_shims PUBLIC ${SHIMS}/include)
# Same C++ dialect as the firmware: device models defined in a test (no RTTI)
# are called through the shims, which UBSan would otherwise vptr-check.
target_compile_options(idf_shims PRIVATE -Wall -Wextra
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)

set(LED_PROTOCOLS_SRC
    ${FIRMWARE_DIR}/components/led_protocols/src/led_protocols.cpp
    ${FIRMWARE_DIR}/components/led_protocols/src/frame_encoder.cpp
    ${FIRMWARE_DIR}/components/led_protocols/src/encoder_dmx512.cpp
    ${FIRMWARE_DIR}/components/led_protocols/src/encoder_nrz.cpp
    ${FIRMWARE_DIR}/components/led_protocols/src/encoder_ribbit.cpp
    ${FIRMWARE_DIR}/components/led_protocols/src/encoder_spi.cpp
)
set(FIRMWARE_INCLUDES
    ${FIRMWARE_DIR}/components/artnet/include
    ${FIRMWARE_DIR}/components/sacn/include
    ${FIRMWARE_DIR}/components/osc/include
    ${FIRMWARE_DIR}/components/fseq_player/include
    ${FIRMWARE_DIR}/components/control_console/include
    ${FIRMWARE_DIR}/components/fpp_sync/include
    ${FIRMWARE_DIR}/components/led_output/include
    ${FIRMWARE_DIR}/components/ui/include
    ${FIRMWARE_DIR}/components/web_config/include
    ${FIRMWARE_DIR}/components/net/include
    ${FIRMWARE_DIR}/components/audio/include
    ${FIRMWARE_DIR}/components/web_config/src
    ${FIRMWARE_DIR}/components/config_store/include
    ${FIRMWARE_DIR}/components/led_protocols/include
    ${FIRMWARE_DIR}/components/led_protocols/src
    ${FIRMWARE_DIR}/components/dmx_manager/include
    ${FIRMWARE_DIR}/components/dmx_manager/src
    ${FIRMWARE_DIR}/components/shield/include
    ${FIRMWARE_DIR}/components/shield/src
)

function(pixfrog_harness name)
    add_executable(${name} ${ARGN})
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${FIRMWARE_INCLUDES})
    target_compile_options(${name} PRIVATE -Wall -Wextra
        $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>
        # /sdcard/... file calls land in the host directory the test picked.
        -include ${SHIMS}/include/vfs_redirect.h)
    target_link_libraries(${name} PRIVATE idf_shims)
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "${PIXFROG_TEST_ENV}")
endfunction()

pixfrog_harness(harness_config_store
    test_config_store_nvs.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
)
pixfrog_harness(harness_dmx_manager
    test_dmx_manager.cpp
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
pixfrog_harness(harness_live
    test_live.cpp
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
pixfrog_harness(harness_dmx_init
    test_dmx_init.cpp
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
# Failed inits leak their partial allocations by design (boot aborts on the
# device): no leak check for this one.
set_tests_properties(harness_dmx_init PROPERTIES ENVIRONMENT
    "ASAN_OPTIONS=detect_leaks=0:abort_on_error=1;UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")

# The real FSEQ player (SD hot-plug, uncompressed / zstd / sparse files,
# seek, desk requests) and the FPP MultiSync receiver driving it.
pixfrog_harness(harness_fseq
    test_fseq.cpp
    ${FIRMWARE_DIR}/components/fseq_player/src/fseq_player.cpp
    ${FIRMWARE_DIR}/components/fseq_player/third_party/zstddeclib.c
    ${FIRMWARE_DIR}/components/fpp_sync/src/fpp_sync.cpp
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
target_include_directories(harness_fseq PRIVATE ${FIRMWARE_DIR}/components/fseq_player/src
                                                ${FIRMWARE_DIR}/components/fseq_player/third_party)
set_source_files_properties(${FIRMWARE_DIR}/components/fseq_player/third_party/zstddeclib.c PROPERTIES
    COMPILE_OPTIONS "-w")

# The PARLIO LED output backend against a recording PARLIO driver: what it
# would put on the bus is decoded back to pixel bytes.
# Both backends are compiled, as on the device; the Kconfig choice keeps one.
set(LED_OUTPUT_SRC ${FIRMWARE_DIR}/components/led_output/src/parlio_output.cpp
    ${FIRMWARE_DIR}/components/led_output/src/frame_copy.cpp
    ${FIRMWARE_DIR}/components/led_output/src/dmx_ports.cpp
    ${FIRMWARE_DIR}/components/led_output/src/lcd_cam_output.cpp)
pixfrog_harness(harness_output
    test_output.cpp
    ${LED_OUTPUT_SRC}
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
# The legacy LCD_CAM backend against a recording RGB panel.
pixfrog_harness(harness_output_lcdcam
    test_output_lcdcam.cpp
    ${LED_OUTPUT_SRC}
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
target_compile_definitions(harness_output_lcdcam PRIVATE CONFIG_PIXFROG_LED_OUTPUT_PARLIO=0)
foreach(t harness_output harness_output_lcdcam)
    target_include_directories(${t} PRIVATE ${FIRMWARE_DIR}/components/led_output/src)
    # Each case re-inits the backend, which allocates its buffers once per boot
    # on the device (never freed by design): no leak check here.
    set_tests_properties(${t} PROPERTIES ENVIRONMENT
        "ASAN_OPTIONS=detect_leaks=0:abort_on_error=1;UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")
endforeach()

# The shield: a V2 read on the I2C bus, the mode of its outputs, and the search
# for the cards of a line that a model answers.
pixfrog_harness(harness_shield
    test_shield.cpp
    ${FIRMWARE_DIR}/components/shield/src/shield.cpp
    ${FIRMWARE_DIR}/components/shield/src/line_job.cpp
    ${FIRMWARE_DIR}/components/shield/src/ribbit_link.cpp
    ${LED_OUTPUT_SRC}
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
target_include_directories(harness_shield PRIVATE ${FIRMWARE_DIR}/components/led_output/src)
set_tests_properties(harness_shield PROPERTIES ENVIRONMENT
    "ASAN_OPTIONS=detect_leaks=0:abort_on_error=1;UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")

pixfrog_harness(harness_receivers
    test_receivers.cpp
    fakes/fseq_fake.cpp
    fakes/net_fake.cpp
    ${FIRMWARE_DIR}/components/artnet/src/artnet.cpp
    ${FIRMWARE_DIR}/components/sacn/src/sacn.cpp
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
set(OSC_SRC ${FIRMWARE_DIR}/components/osc/src/osc.cpp ${FIRMWARE_DIR}/components/osc/src/osc_commands.cpp)
pixfrog_harness(harness_osc
    test_osc.cpp
    ${FIRMWARE_DIR}/components/shield/src/line_job.cpp
    fakes/fseq_fake.cpp
    fakes/modules_fake.cpp
    ${OSC_SRC}
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
pixfrog_harness(harness_console
    test_console.cpp
    ${FIRMWARE_DIR}/components/shield/src/line_job.cpp
    fakes/fseq_fake.cpp
    fakes/net_fake.cpp
    fakes/modules_fake.cpp
    ${FIRMWARE_DIR}/components/control_console/src/control_console.cpp
    ${FIRMWARE_DIR}/components/sacn/src/sacn.cpp
    ${OSC_SRC}
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)

# web_config: the real handlers + cJSON (vendored, the library IDF ships) +
# the gzipped SPA and its drawing engine linked in as the same _binary_*_gz_*
# symbols the firmware's EMBED gets.
add_library(cjson STATIC ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON/cJSON.c)
target_include_directories(cjson PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cJSON)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(WEB_GZ_DIR ${CMAKE_CURRENT_BINARY_DIR}/webui)
file(MAKE_DIRECTORY ${WEB_GZ_DIR})
set(WEB_BLOBS)
foreach(file src/web_ui.html engine/engine.wasm)
    get_filename_component(name ${file} NAME)
    add_custom_command(
        OUTPUT ${WEB_GZ_DIR}/${name}.o
        COMMAND ${Python3_EXECUTABLE} -c
                "import gzip,sys; open(sys.argv[2],'wb').write(gzip.compress(open(sys.argv[1],'rb').read(),9,mtime=0))"
                ${FIRMWARE_DIR}/components/web_config/${file} ${WEB_GZ_DIR}/${name}.gz
        COMMAND ld -r -b binary -z noexecstack -o ${name}.o ${name}.gz
        WORKING_DIRECTORY ${WEB_GZ_DIR}
        DEPENDS ${FIRMWARE_DIR}/components/web_config/${file}
        VERBATIM)
    list(APPEND WEB_BLOBS ${WEB_GZ_DIR}/${name}.o)
endforeach()

# A library, so targets in other directories (tests/fuzz) can link the blobs.
add_library(webui_blob STATIC ${WEB_BLOBS})
set_target_properties(webui_blob PROPERTIES LINKER_LANGUAGE C)

set(WEB_SOURCES
    ${FIRMWARE_DIR}/components/shield/src/line_job.cpp
    ${FIRMWARE_DIR}/components/artnet/src/artnet.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fseq_fake.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/net_fake.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/modules_fake.cpp
    ${FIRMWARE_DIR}/components/web_config/src/web_config.cpp
    ${FIRMWARE_DIR}/components/web_config/src/web_util.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_show.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_live.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_config.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_stage.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_midi.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_ribbit.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_status.cpp
    ${FIRMWARE_DIR}/components/web_config/src/web_push.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_system.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_fseq.cpp
    ${FIRMWARE_DIR}/components/web_config/src/web_mdns.cpp
    ${FIRMWARE_DIR}/components/sacn/src/sacn.cpp
    ${OSC_SRC}
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_PROTOCOLS_SRC}
)
pixfrog_harness(harness_web test_web.cpp ${WEB_SOURCES})
target_link_libraries(harness_web PRIVATE cjson webui_blob)
target_compile_definitions(harness_web PRIVATE PIXFROG_HARNESS_REAL_WEB)

# The real API on a TCP port for the SPA browser tests (tests/web).
add_executable(pixfrog_api_host ${CMAKE_CURRENT_SOURCE_DIR}/../web/api_host.cpp ${WEB_SOURCES})
target_include_directories(pixfrog_api_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${FIRMWARE_INCLUDES})
target_compile_options(pixfrog_api_host PRIVATE -Wall -Wextra -fno-exceptions -fno-rtti)
target_compile_definitions(pixfrog_api_host PRIVATE PIXFROG_HARNESS_REAL_WEB)
target_link_libraries(pixfrog_api_host PRIVATE idf_shims cjson webui_blob)

# libFuzzer targets reuse the source lists above (a child scope sees them).
if(PIXFROG_FUZZ)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../fuzz ${CMAKE_BINARY_DIR}/fuzz)
endif()

# The speaker: the real audio driver on the I2C + I2S shims, an ES8311 model.
pixfrog_harness(harness_audio test_audio.cpp ${FIRMWARE_DIR}/components/audio/src/audio.cpp)
target_include_directories(harness_audio PRIVATE ${FIRMWARE_DIR}/components/audio/src)

# The UI hardware layer (display, encoder, backlight drivers) and ui.cpp's task
# loop, once per display Kconfig; menu.cpp is faked (the emulator covers it).
set(UI_SRC ${FIRMWARE_DIR}/components/ui/src)
set(UI_COMMON test_ui.cpp fakes/menu_fake.cpp fakes/audio_fake.cpp ${UI_SRC}/ui.cpp ${UI_SRC}/encoder_seesaw.cpp
    ${UI_SRC}/splash.cpp ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp)
set(UI_TFT ${UI_SRC}/canvas_tft.cpp ${UI_SRC}/backlight.cpp ${UI_SRC}/tft_backlight_pwm.cpp
    ${UI_SRC}/font_data.cpp ${UI_SRC}/splash_anim.cpp)
pixfrog_harness(harness_ui_oled ${UI_COMMON} ${UI_SRC}/oled_ssd1306.cpp ${UI_SRC}/canvas_oled.cpp
    ${UI_SRC}/font_oled.cpp ${UI_SRC}/splash_oled.cpp)
pixfrog_harness(harness_ui_nv3007 ${UI_COMMON} ${UI_TFT} ${UI_SRC}/tft_nv3007.cpp)
target_compile_definitions(harness_ui_nv3007 PRIVATE CONFIG_PIXFROG_DISPLAY_TFT=1
    CONFIG_PIXFROG_DISPLAY_NV3007=1 CONFIG_CACHE_L1_CACHE_LINE_SIZE=64)
pixfrog_harness(harness_ui_nv3007_rot180 ${UI_COMMON} ${UI_TFT} ${UI_SRC}/tft_nv3007.cpp)
target_compile_definitions(harness_ui_nv3007_rot180 PRIVATE CONFIG_PIXFROG_DISPLAY_TFT=1
    CONFIG_PIXFROG_DISPLAY_NV3007=1 CONFIG_PIXFROG_NV3007_ROT180=1
    CONFIG_CACHE_L1_CACHE_LINE_SIZE=64)
pixfrog_harness(harness_ui_st7789 ${UI_COMMON} ${UI_TFT} ${UI_SRC}/tft_st7789.cpp)
target_compile_definitions(harness_ui_st7789 PRIVATE CONFIG_PIXFROG_DISPLAY_TFT=1)
foreach(t harness_ui_oled harness_ui_nv3007 harness_ui_nv3007_rot180 harness_ui_st7789)
    target_include_directories(${t} PRIVATE ${UI_SRC} ${CMAKE_CURRENT_SOURCE_DIR}/fakes)
    # Buses, devices and panels are created once per boot on the device; the
    # cases re-create them freely.
    set_tests_properties(${t} PROPERTIES ENVIRONMENT
        "ASAN_OPTIONS=detect_leaks=0:abort_on_error=1;UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")
endforeach()

# main.cpp: app_main() boots every real module (OLED UI build, menu faked) and
# the render task is driven frame by frame — Art-Net in, PARLIO wire out.
pixfrog_harness(harness_boot
    test_boot.cpp
    fakes/menu_fake.cpp
    ${FIRMWARE_DIR}/main/main.cpp
    ${FIRMWARE_DIR}/components/net/src/net.cpp
    ${FIRMWARE_DIR}/components/artnet/src/artnet.cpp
    ${FIRMWARE_DIR}/components/sacn/src/sacn.cpp
    ${OSC_SRC}
    ${FIRMWARE_DIR}/components/fpp_sync/src/fpp_sync.cpp
    ${FIRMWARE_DIR}/components/fseq_player/src/fseq_player.cpp
    ${FIRMWARE_DIR}/components/fseq_player/third_party/zstddeclib.c
    ${FIRMWARE_DIR}/components/control_console/src/control_console.cpp
    ${FIRMWARE_DIR}/components/web_config/src/web_config.cpp
    ${FIRMWARE_DIR}/components/web_config/src/web_util.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_show.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_live.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_config.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_stage.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_midi.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_ribbit.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_status.cpp
    ${FIRMWARE_DIR}/components/web_config/src/web_push.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_system.cpp
    ${FIRMWARE_DIR}/components/web_config/src/api_fseq.cpp
    ${FIRMWARE_DIR}/components/web_config/src/web_mdns.cpp
    ${FIRMWARE_DIR}/components/shield/src/shield.cpp
    ${FIRMWARE_DIR}/components/shield/src/line_job.cpp
    ${FIRMWARE_DIR}/components/shield/src/ribbit_link.cpp
    ${FIRMWARE_DIR}/components/audio/src/audio.cpp
    ${FIRMWARE_DIR}/components/dmx_manager/src/dmx_manager.cpp
    ${FIRMWARE_DIR}/components/config_store/src/config_store.cpp
    ${LED_OUTPUT_SRC}
    ${LED_PROTOCOLS_SRC}
    ${UI_SRC}/ui.cpp ${UI_SRC}/encoder_seesaw.cpp ${UI_SRC}/splash.cpp ${UI_SRC}/oled_ssd1306.cpp
    ${UI_SRC}/canvas_oled.cpp ${UI_SRC}/font_oled.cpp ${UI_SRC}/splash_oled.cpp
)
target_include_directories(harness_boot PRIVATE ${FIRMWARE_DIR}/boards ${FIRMWARE_DIR}/components/audio/src ${FIRMWARE_DIR}/components/led_output/src
    ${FIRMWARE_DIR}/components/fseq_player/src ${FIRMWARE_DIR}/components/fseq_player/third_party ${UI_SRC}
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes)
target_link_libraries(harness_boot PRIVATE cjson webui_blob)
# app_main() runs once per case; the device runs it once per boot.
set_tests_properties(harness_boot PROPERTIES ENVIRONMENT
    "ASAN_OPTIONS=detect_leaks=0:abort_on_error=1;UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")
