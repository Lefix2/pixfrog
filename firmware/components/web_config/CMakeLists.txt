idf_component_register(
    SRCS "src/web_config.cpp" "src/web_util.cpp" "src/api_show.cpp" "src/api_live.cpp" "src/api_config.cpp" "src/api_stage.cpp" "src/api_midi.cpp" "src/api_ribbit.cpp" "src/api_status.cpp" "src/web_push.cpp" "src/api_system.cpp" "src/api_fseq.cpp" "src/web_mdns.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES
        artnet
        audio
        esp_http_server
        config_store
        dmx_manager
        fpp_sync
        fseq_player
        net
        led_output
        led_protocols
        osc
        sacn
        shield
        ui
        esp_system
        esp_timer
        lwip
        esp_app_format
        app_update
        mbedtls
        json
        espcoredump
        esp_partition
        freertos
)

# The SPA and its drawing engine (engine/build.sh) ship gzipped (~635 KB →
# ~222 KB): httpd serves one request at a time, so every byte of a page load
# stalls the API polls behind it. Python's gzip with mtime=0 keeps the blobs
# reproducible.
idf_build_get_property(python PYTHON)
foreach(file src/web_ui.html engine/engine.wasm)
    get_filename_component(name "${file}" NAME)
    string(MAKE_C_IDENTIFIER "${name}_gz" target)
    set(gz "${CMAKE_CURRENT_BINARY_DIR}/${name}.gz")
    add_custom_command(
        OUTPUT "${gz}"
        COMMAND "${python}" -c
                "import gzip,sys; open(sys.argv[2],'wb').write(gzip.compress(open(sys.argv[1],'rb').read(),9,mtime=0))"
                "${CMAKE_CURRENT_SOURCE_DIR}/${file}" "${gz}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${file}"
        VERBATIM)
    add_custom_target(${target} DEPENDS "${gz}")
    target_add_binary_data(${COMPONENT_LIB} "${gz}" BINARY DEPENDS ${target})
endforeach()
