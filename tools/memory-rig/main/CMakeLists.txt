set(REPO "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(FW "${REPO}/firmware/main")
set(GEN "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(GLOB PROFILE_FILES "${REPO}/profiles/*.json")
idf_component_register(SRCS "main.c" "${FW}/profiles.c" "${FW}/rest.c" "${GEN}/profiles_data.c" INCLUDE_DIRS "${FW}"
    REQUIRES canary_core PRIV_REQUIRES cn_mem esp_psram heap esp_timer fatfs wear_levelling driver esp_adc)
add_custom_command(OUTPUT "${GEN}/profiles_data.c"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${GEN}"
    COMMAND python "${REPO}/tools/gen_assets.py" --web "${REPO}/firmware/web" --profiles "${REPO}/profiles" --out "${GEN}"
    DEPENDS ${PROFILE_FILES} "${REPO}/tools/gen_assets.py" VERBATIM)
set_source_files_properties("${GEN}/profiles_data.c" PROPERTIES GENERATED TRUE)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_CANARY_BOARD_WICAN_PRO=1)
cn_use_big_memory(${COMPONENT_LIB})
