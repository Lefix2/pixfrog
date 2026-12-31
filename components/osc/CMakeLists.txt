idf_component_register(
    SRCS "src/osc.cpp" "src/osc_commands.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES
        lwip
        esp_timer
        config_store
        dmx_manager
        fseq_player
        led_protocols
        freertos
)
