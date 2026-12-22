set(FW "${CMAKE_CURRENT_LIST_DIR}/../../../firmware/main")
idf_component_register(SRCS "main.c" "${FW}/crash.c" INCLUDE_DIRS "${FW}"
    REQUIRES canary_core PRIV_REQUIRES esp_timer esp_system esp_app_format driver esp_adc nvs_flash esp_http_server esp_wifi esp_event)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_CANARY_BOARD_WICAN_PRO=1)
