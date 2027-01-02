idf_component_register(
    SRCS "src/dmx_manager.cpp"
    INCLUDE_DIRS "include"
    REQUIRES led_protocols config_store esp_common esp_timer freertos
)

# It runs on the tasks of the frame, whose stacks are 4 to 4.6 kB: a function that
# takes a third of one does not build.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wframe-larger-than=1536)
