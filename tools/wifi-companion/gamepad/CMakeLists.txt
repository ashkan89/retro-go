idf_component_register(SRCS "gamepad.c" "../../../components/retro-go/rg_gamepad_map.c"
    INCLUDE_DIRS "../../../components/retro-go"
    PRIV_REQUIRES main bluepad32 nvs_flash esp_timer)
target_include_directories(${COMPONENT_LIB} PRIVATE "${PROJECT_DIR}/main")


