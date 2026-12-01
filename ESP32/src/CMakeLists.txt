idf_component_register(
    SRCS "main.c"
         "app/app.c" "app/settings.c"
         "pet/pet.c" "pet/face.c"
         "games/games.c" "games/game_screen.c"
         "input/button.c" "input/gesture.c"
         "sensors/services.c" "sensors/battery.c" "board/board.c"
         "audio/audio.c" "audio/acoustics.c" "audio/codec.c" "audio/wav.c"
         "ui/ui.c" "ui/widgets.c" "ui/clock_face.c" "ui/utility_art.c" "diagnostics/performance.c"
         "display/display_port.c" "display/esp_lcd_st77916.c" "display/font.c"
    INCLUDE_DIRS "."
    REQUIRES driver esp_lcd esp_adc esp_timer nvs_flash fatfs sdmmc esp_app_format)
