idf_component_register(
    SRCS "main.c"
         "app/app.c" "app/messages.c" "app/message_archive.c" "app/settings.c" "app/settings_browser.c" "app/alarm.c" "app/alarm_screen.c" "app/stopwatch.c" "app/pomodoro.c" "app/voice_command.c"
         "app/settings_backup.c" "app/settings_backup_files.c" "app/settings_backup_io.c" "app/settings_backup_screen.c"
         "pet/pet.c" "pet/face.c" "pet/face_curve.c" "pet/name_screen.c" "pet/night_screen.c" "pet/personal_screen.c"
         "games/games.c" "games/game_screen.c"
         "input/button.c" "input/gesture.c"
         "sensors/services.c" "sensors/battery.c" "board/board.c"
         "audio/audio.c" "audio/acoustics.c" "audio/music_beat.c" "audio/codec.c" "audio/wav.c" "audio/pet_voice.c" "audio/welcome_voice.c"
         "audio/recordings.c" "audio/recordings_screen.c"
         "audio/speech_segment.c" "audio/speech_screen.c"
         "audio/mp3_source.c" "audio/mp3_index.c" "audio/id3.c" "audio/wav_source.c" "audio/src16.c" "audio/tracks_screen.c" "audio/player_backdrop.c"
         "audio/radio_playback.c"
         "audio/message_storage.c" "audio/message_outbox.c"
                "ui/ui.c" "ui/edge_hint.c" "ui/startup_ring.c" "ui/carousel_cache.c" "ui/carousel_digits.c" "ui/widgets.c" "ui/value_wheel.c" "ui/palette_picker.c" "ui/clock_face.c" "ui/utility_art.c" "ui/message_history.c" "ui/message_transition.c" "ui/message_waveform.c" "ui/welcome_screen.c" "diagnostics/performance.c"
         "network/network.c" "network/network_clock.c" "network/network_screen.c" "network/network_https.c" "network/setup_portal.c" "network/service_profile.c"
         "network/setup_captive_dns.c"
         "network/usb_setup.c" "network/usb_setup_descriptors.c"
         "network/weather_data.c" "network/weather_service.c" "network/weather_screen.c" "network/weather_places.c"
         "network/radio_stream.c" "network/hosted_music.c" "network/music_login_screen.c" "network/speech_gateway.c"
         "network/message_transport.c" "network/message_wire.c" "network/message_service.c"
         "network/remote_settings.c"
         "network/ota_https.c" "network/ota_image.c" "network/ota_update.c" "network/remote_firmware.c"
         "display/display_port.c" "display/esp_lcd_st77916.c" "display/font.c" "display/ui_font.c" "display/emoji_font.c" "display/emoji_asset.c"
         "diagnostics/audio_probe.c" "diagnostics/ota_boot.c" "diagnostics/diagnostic_log.c" "diagnostics/diagnostic_spool.c" "diagnostics/diagnostic_crash.c"
         "audio/wake_word.c" "audio/speech_interrupt.c" "audio/speech_echo_fit.c" "audio/speech_afe_probe.c"
         "audio/name_model/name_wake.c" "audio/name_model/vendor/pww_engine.c" "audio/name_model/vendor/pww_frontend.c"
         "audio/speech_echo_spectrum.c"
         "audio/speech_direction_probe.c"
         "audio/speech_echo_evidence.c"
    INCLUDE_DIRS "."
    EMBED_FILES "audio/pet_voice.pcm" "audio/action_voice.zlib" "audio/welcome_voice.mp3"
    EMBED_TXTFILES "network/setup_portal.html"
    REQUIRES driver esp_lcd esp_adc esp_timer nvs_flash fatfs sdmmc esp_app_format
             esp_driver_usb_serial_jtag esp_event esp_netif esp_wifi hal
             esp_http_client esp_http_server esp-tls mbedtls json app_update bootloader_support
    PRIV_REQUIRES spi_flash esp_partition espcoredump mqtt espressif__mdns espressif__esp_audio_codec wake_model espressif__dl_fft)

target_compile_definitions(${COMPONENT_LIB} PRIVATE PETBOX_MUSIC_VOICE)
target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=sdmmc_read_sectors" "LINKER:--wrap=sdmmc_write_sectors"
    "LINKER:--wrap=netif_remove")

idf_component_get_property(petbox_mqtt mqtt COMPONENT_LIB)
target_compile_options(${petbox_mqtt} PRIVATE "-include${CMAKE_CURRENT_LIST_DIR}/network/mqtt_task_stack.h")

if(PETBOX_GIFT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PETBOX_FACE_GIFT)
endif()

idf_component_get_property(petbox_lvgl lvgl__lvgl COMPONENT_LIB)
# Пул во внешней памяти вмещает постоянные экраны. Меню LVGL ограничивает размер 128 КиБ.
target_compile_definitions(${petbox_lvgl} PUBLIC LV_MEM_SIZE=196608 LV_USE_IMGFONT=1)
target_compile_definitions(${petbox_lvgl} PRIVATE LV_FONT_MONTSERRAT_20=1 LV_FONT_MONTSERRAT_38=1 LV_FONT_MONTSERRAT_48=1 LV_MEM_POOL_ALLOC=Display_LvglPool
    "LV_MEM_POOL_INCLUDE=\"${CMAKE_CURRENT_LIST_DIR}/display/lvgl_pool.h\"")
