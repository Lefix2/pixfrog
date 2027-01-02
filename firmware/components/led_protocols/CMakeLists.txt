idf_component_register(
    SRCS
        "src/led_protocols.cpp"
        "src/frame_encoder.cpp"
        "src/encoder_dmx512.cpp"
        "src/encoder_nrz.cpp"
        "src/encoder_ribbit.cpp"
        "src/encoder_spi.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_common
)

# It runs on the tasks of the frame, whose stacks are 4 to 4.6 kB: a function that
# takes a third of one does not build.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wframe-larger-than=1536)
