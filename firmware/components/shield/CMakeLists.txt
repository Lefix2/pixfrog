idf_component_register(
    SRCS "src/shield.cpp" "src/line_job.cpp" "src/ribbit_link.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES driver config_store led_protocols
    PRIV_REQUIRES dmx_manager led_output esp_rom hal soc esp_timer freertos
)
