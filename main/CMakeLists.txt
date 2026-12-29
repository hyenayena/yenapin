idf_component_register(
	SRCS main.c audio.c talk_key.c store.c wifi.c proto.c link.c ota.c ui.c
		ui_ask.c ui_battery.c ui_box.c ui_chat.c ui_dive.c ui_home.c ui_keyboard.c ui_kit.c ui_light.c ui_menu.c ui_ota.c ui_perf.c ui_swipe.c ui_talk.c ui_wifi.c ui_yena.c
		emoji.c battery.c power.c eyes.c eyes_draw.c sip.c prop.c slice.c cores.c plog.c
	INCLUDE_DIRS .
	REQUIRES esp_driver_i2c esp_driver_i2s esp_driver_gpio esp_lcd nvs_flash esp_wifi esp_netif esp_event esp_timer esp_http_client esp_https_ota app_update esp_app_format mbedtls esp_partition spi_flash
	EMBED_FILES fonts/Inter-Regular.ttf fonts/Inter-SemiBold.ttf emoji/emoji.bin eyes/calm.json eyes/angry.json eyes/sad.json eyes/sleepy.json eyes/listening.json eyes/thinking.json eyes/speaking.json eyes/oops.json)

# Tasks made without a core go to the system's core (cores.c).
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=xTaskCreatePinnedToCore" "-u __wrap_xTaskCreatePinnedToCore"
	"-Wl,--wrap=esp_lcd_new_panel_io_spi" "-Wl,--wrap=bsp_display_brightness_set")

idf_component_get_property(LVGL_LIB lvgl__lvgl COMPONENT_LIB)
target_compile_options(${LVGL_LIB} PRIVATE -DLV_LVGL_H_INCLUDE_SIMPLE -Wno-error=attributes -Wno-error=cpp)
