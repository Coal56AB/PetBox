idf_component_register(
    SRCS "main.c" "app.c" "button.c" "services.c" "board.c" "battery.c" "settings.c" "gesture.c" "games.c"
         "audio.c" "acoustics.c" "codec.c" "wav.c" "pet.c" "ui.c" "performance.c"
         "display_port.c" "display/esp_lcd_st77916.c" "display/font.c"
    INCLUDE_DIRS "." "display"
    REQUIRES driver esp_lcd esp_adc esp_timer nvs_flash fatfs sdmmc esp_app_format)
