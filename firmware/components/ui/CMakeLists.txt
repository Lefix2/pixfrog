set(srcs
    "src/ui.cpp"
    "src/menu.cpp"
    "src/menu_common.cpp"
    "src/menu_screens.cpp"
    "src/menu_nodes.cpp"
    "src/menu_edit.cpp"
    "src/encoder_seesaw.cpp"
    "src/font_data.cpp"
    "src/splash.cpp"
    "src/splash_anim.cpp"
)

set(requires audio driver esp_common esp_timer esp_app_format config_store dmx_manager fpp_sync fseq_player led_output freertos web_config sacn osc net shield)

if(CONFIG_PIXFROG_DISPLAY_TFT)
    # backlight.cpp (policy) + tft_backlight_pwm.cpp (LEDC backend): TFT only —
    # the OLED has no backlight.
    list(APPEND srcs "src/canvas_tft.cpp" "src/backlight.cpp" "src/tft_backlight_pwm.cpp")
    if(CONFIG_PIXFROG_DISPLAY_NV3007)
        list(APPEND srcs "src/tft_nv3007.cpp")
    else()
        list(APPEND srcs "src/tft_st7789.cpp")
    endif()
    list(APPEND requires esp_lcd)
else()
    list(APPEND srcs "src/oled_ssd1306.cpp" "src/canvas_oled.cpp" "src/font_oled.cpp"
                     "src/splash_oled.cpp")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES ${requires}
)
