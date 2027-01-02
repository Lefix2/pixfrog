idf_component_register(
    SRCS "src/lcd_cam_output.cpp" "src/parlio_output.cpp" "src/frame_copy.cpp" "src/dmx_ports.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_hw_support esp_lcd esp_mm esp_common esp_timer driver esp_driver_parlio led_protocols dmx_manager config_store freertos
)

# It runs on the tasks of the frame, whose stacks are 4 to 4.6 kB: a function that
# takes a third of one does not build.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wframe-larger-than=1536)
