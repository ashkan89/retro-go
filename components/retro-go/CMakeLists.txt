set(COMPONENT_SRCDIRS ". drivers/audio fonts libs/netplay libs/lodepng")
set(COMPONENT_ADD_INCLUDEDIRS ". libs/netplay libs/lodepng")
if((IDF_VERSION_MAJOR EQUAL 5) AND (IDF_VERSION_MINOR GREATER 2)) # esp-idf 5.3+
    set(COMPONENT_REQUIRES "spi_flash fatfs app_update json nvs_flash esp_adc esp_timer esp_psram esp_wifi esp_http_client esp_driver_ledc esp_driver_rmt esp_driver_i2s driver")
    if(IDF_TARGET STREQUAL "esp32")
        list(APPEND COMPONENT_REQUIRES esp_driver_dac)
    endif()
elseif(IDF_VERSION_MAJOR EQUAL 5) # esp-idf 5.0 - 5.2
    set(COMPONENT_REQUIRES "spi_flash fatfs app_update json nvs_flash esp_adc esp_timer esp_psram esp_wifi esp_http_client")
else() # esp-idf 4.1 - 4.4
    set(COMPONENT_REQUIRES "spi_flash fatfs app_update esp_adc_cal json nvs_flash esp_wifi esp_http_client")
endif()

if(IDF_TARGET STREQUAL "esp32s3" OR IDF_TARGET STREQUAL "esp32p4")
    list(APPEND COMPONENT_REQUIRES usb usb_host_hid esp_tinyusb)
endif()

list(APPEND COMPONENT_REQUIRES mbedtls)
if(IDF_TARGET STREQUAL "esp32p4")
    # Both board families use IDF_TARGET=esp32p4, but the SDK register maps
    # and startup code are mutually exclusive. A reused sdkconfig can retain
    # the previous revision even when SDKCONFIG_DEFAULTS selects a new board.
    if((RG_BUILD_TARGET MATCHES "^RG_TARGET_ESP32_P4X_" AND CONFIG_ESP32P4_SELECTS_REV_LESS_V3) OR
       (RG_BUILD_TARGET MATCHES "^RG_TARGET_ESP32_P4_N16R32_" AND NOT CONFIG_ESP32P4_SELECTS_REV_LESS_V3))
        message(FATAL_ERROR "${RG_BUILD_TARGET} and sdkconfig select different ESP32-P4 revisions. Use a fresh sdkconfig for this board.")
    endif()
    if(RG_BUILD_TARGET MATCHES "^RG_TARGET_ESP32_P4X_" AND CONFIG_ESP32P4_REV_MIN_FULL LESS 301)
        message(FATAL_ERROR "${RG_BUILD_TARGET} requires ESP32-P4 revision 3.1 or later. Use a fresh sdkconfig for this board.")
    endif()
    if(CONFIG_ESP32P4_SELECTS_REV_LESS_V3 AND CONFIG_ESP_FORCE_400MHZ_ON_REV_LESS_V3 AND
       NOT (IDF_VERSION_MAJOR EQUAL 5 AND IDF_VERSION_MINOR EQUAL 5 AND IDF_VERSION_PATCH EQUAL 5))
        message(FATAL_ERROR "The pre-v3 400 MHz clock patch requires ESP-IDF 5.5.5.")
    endif()
    list(APPEND COMPONENT_REQUIRES esp_driver_ppa esp_wifi_remote esp_hosted esp_lcd esp_mm)
    list(APPEND COMPONENT_REQUIRES bt)
    if(CONFIG_RG_BLUETOOTH AND CONFIG_ESP_HOSTED_CP_TARGET_ESP32C61)
        if(NOT CONFIG_ESP_HOSTED_NIMBLE_HCI_VHCI OR CONFIG_BT_NIMBLE_TRANSPORT_UART)
            message(FATAL_ERROR "C61 Bluetooth requires Hosted NimBLE VHCI. Select a fresh board sdkconfig.")
        endif()
    endif()
endif()
register_component()

if(RG_BUILD_TARGET MATCHES "^RG_TARGET_ESP32_(S3_N(16R8|8R2)_|P4X?_)")
    set_property(SOURCE rg_gui.c rg_audio.c drivers/audio/i2s.c APPEND PROPERTY
        COMPILE_DEFINITIONS RG_ENABLE_MENU_SOUNDS=1)
endif()

if(IDF_TARGET STREQUAL "esp32s3" OR IDF_TARGET STREQUAL "esp32p4")
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=usb_host_device_open")
endif()

set(rg_size_option -Os)
if(IDF_TARGET STREQUAL "esp32p4")
    # Each app links its own copy of IDF. Use GCC's smallest code generation
    # for the SDK while keeping the explicit optimization levels of hot paths.
    if(RG_BUILD_RELEASE AND CONFIG_COMPILER_OPTIMIZATION_SIZE)
        set(rg_size_option -Oz)
        idf_build_replace_option_from_property(COMPILE_OPTIONS "-Os" "${rg_size_option}")
    endif()

    # Pre-v3 boards use the repository's qualified-silicon clock override.
    # Keep the stock clock driver for P4X and for stock-frequency builds.
    if(CONFIG_ESP_FORCE_400MHZ_ON_REV_LESS_V3 AND CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ EQUAL 400)
        idf_component_get_property(hw_support esp_hw_support COMPONENT_LIB)
        get_target_property(hw_sources ${hw_support} SOURCES)
        list(FILTER hw_sources EXCLUDE REGEX "/esp32p4/rtc_clk[.]c$")
        list(APPEND hw_sources "${CMAKE_CURRENT_LIST_DIR}/../../esp-idf-patch/v5.5.5/rtc_clk.c")
        set_property(TARGET ${hw_support} PROPERTY SOURCES "${hw_sources}")
    endif()

    # Apply P4 UTMI host detection and speed policy at initialization and
    # after recovery, before the hub driver powers the root port.
    target_link_options(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=usb_dwc_hal_init"
        "-Wl,--wrap=usb_dwc_hal_core_soft_reset")

    # ESP-Hosted 2.13.1 starts its transport from a global constructor. On
    # this XiP P4 port that runs before the application can power VDD_IO_5
    # and initialize the runtime. Start it explicitly in rg_network_init().
    idf_component_get_property(hosted_lib espressif__esp_hosted COMPONENT_LIB)
    get_target_property(hosted_sources ${hosted_lib} SOURCES)
    list(LENGTH hosted_sources hosted_source_count)
    list(FILTER hosted_sources EXCLUDE REGEX "(^|/)port_esp_hosted_host_init[.]c$")
    list(LENGTH hosted_sources hosted_filtered_count)
    if(hosted_filtered_count EQUAL hosted_source_count)
        message(FATAL_ERROR "ESP-Hosted startup source changed; review explicit radio initialization")
    endif()

    include(${CMAKE_CURRENT_LIST_DIR}/p4_sdmmc.cmake)

    # Reset and board-selected speeds below the SDIO maximum are expected at
    # startup. Change those messages on a build-local copy of the driver.
    if(CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE)
        idf_component_get_property(hosted_dir espressif__esp_hosted COMPONENT_DIR)
        set(sdio_source "${hosted_dir}/host/drivers/transport/sdio/sdio_drv.c")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sdio_source}")
        file(READ "${sdio_source}" sdio_driver)
        foreach(message_prefix "Reset slave using GPIO" "SDIO clock freq set to")
            set(warning_call "ESP_LOGW(TAG, \"${message_prefix}")
            string(FIND "${sdio_driver}" "${warning_call}" warning_pos)
            if(warning_pos EQUAL -1)
                message(FATAL_ERROR "ESP-Hosted SDIO log changed. Review the log level adjustment for ${message_prefix}.")
            endif()
            string(REPLACE "${warning_call}" "ESP_LOGI(TAG, \"${message_prefix}" sdio_driver "${sdio_driver}")
        endforeach()
        # Keep RX accounting inside the same lock as the transfer. A warm
        # switch must save the counters after the last completed packet.
        set(rx_end "sdio_rx_byte_count = sdio_rx_byte_count % ESP_RX_BYTE_MAX;")
        set(rx_unlock "SDIO_DRV_UNLOCK();\n\n\t\t//TODO: unclear, on failure case")
        set(resume_point "release_slave_reset_gpio_post_wakeup();")
        foreach(anchor "${rx_end}" "${rx_unlock}" "${resume_point}" "int ensure_slave_bus_ready(void *bus_handle)")
            string(FIND "${sdio_driver}" "${anchor}" pos)
            if(pos EQUAL -1)
                message(FATAL_ERROR "ESP-Hosted SDIO driver changed. Review the app handoff patch.")
            endif()
        endforeach()
        string(REPLACE "${rx_unlock}" "//TODO: unclear, on failure case" sdio_driver "${sdio_driver}")
        string(REPLACE "${rx_end}" "${rx_end}\n\t\tSDIO_DRV_UNLOCK();" sdio_driver "${sdio_driver}")
        string(REPLACE "${resume_point}"
            "${resume_point}\n\tif (rg_hosted_sdio_resume(bus_handle)) return ESP_OK;"
            sdio_driver "${sdio_driver}")
        string(REPLACE "int ensure_slave_bus_ready(void *bus_handle)"
            "#include \"${CMAKE_CURRENT_LIST_DIR}/rg_hosted_sdio.inc\"\nint ensure_slave_bus_ready(void *bus_handle)"
            sdio_driver "${sdio_driver}")
        set(sdio_patched "${CMAKE_CURRENT_BINARY_DIR}/esp_hosted_sdio_drv.c")
        file(CONFIGURE OUTPUT "${sdio_patched}" CONTENT "${sdio_driver}" @ONLY)
        list(FILTER hosted_sources EXCLUDE REGEX "(^|/)sdio_drv[.]c$")
        list(APPEND hosted_sources "${sdio_patched}")

        # A failed SDIO register access during a warm start must reach the
        # driver's normal card-init retry path instead of aborting the P4.
        set(port_source "${hosted_dir}/host/port/esp/freertos/src/port_esp_hosted_host_sdio.c")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${port_source}")
        file(READ "${port_source}" port_driver)
        string(REGEX REPLACE "ESP_ERROR_CHECK\\(([^\n]+)\\);" "ESP_RETURN_ON_ERROR(\\1, TAG, \"SDIO setup failed\");"
            port_driver "${port_driver}")
        set(port_patched "${CMAKE_CURRENT_BINARY_DIR}/esp_hosted_port_sdio.c")
        file(CONFIGURE OUTPUT "${port_patched}" CONTENT "#include \"esp_check.h\"\n${port_driver}" @ONLY)
        list(FILTER hosted_sources EXCLUDE REGEX "(^|/)port_esp_hosted_host_sdio[.]c$")
        list(APPEND hosted_sources "${port_patched}")
    endif()
    set_property(TARGET ${hosted_lib} PROPERTY SOURCES "${hosted_sources}")

    target_sources(${COMPONENT_LIB} PRIVATE drivers/display/p4_pixels.S)
    if(RG_P4_SELFTEST)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE RG_P4_SELFTEST=1)
    endif()
endif()

if(RG_SEPARATE_DISPLAY_AUDIO)
    component_compile_options(-DRG_SEPARATE_DISPLAY_AUDIO=1)
endif()

# Small size is preferred because of the small cache and most things here aren't performance sensitive!
# rg_display and rg_audio benefit from higher optimization (which of -O2 or -O3 is better depends...)

component_compile_options(
    -DLODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
    -DLODEPNG_NO_COMPILE_ERROR_TEXT
    ${rg_size_option}
    -Wno-unused-function
)
set_source_files_properties(
    rg_audio.c rg_display.c rg_utils.c rg_surface.c libs/lodepng/lodepng.c
    PROPERTIES COMPILE_FLAGS
    -O2
)
if(RG_BUILD_TARGET MATCHES "^RG_TARGET_ESP32_P4X_")
    set_source_files_properties(drivers/audio/i2s.c PROPERTIES COMPILE_OPTIONS -O2)
endif()
if(rg_size_option STREQUAL "-Oz")
    # PNG decoding is used for artwork and screenshots, outside the frame loop.
    set_source_files_properties(libs/lodepng/lodepng.c PROPERTIES COMPILE_FLAGS -Oz)
endif()

# N8R2 launchers have a 0x170000 app budget. PNG artwork runs in the low-priority
# artwork task. The separate display core also lets the small-flash launcher favour
# compact display/surface/helpers code while keeping I2S at -O2.
if(RG_SEPARATE_DISPLAY_AUDIO AND RG_BUILD_TARGET MATCHES "_N8R2_")
    set_source_files_properties(libs/lodepng/lodepng.c rg_display.c rg_surface.c rg_utils.c PROPERTIES COMPILE_FLAGS -Os)
endif()

if(RG_ENABLE_NETPLAY)
    component_compile_options(-DRG_ENABLE_NETWORKING -DRG_ENABLE_NETPLAY)
elseif(RG_ENABLE_NETWORKING)
    component_compile_options(-DRG_ENABLE_NETWORKING)
endif()

if(RG_ENABLE_PROFILING)
    component_compile_options(-DRG_ENABLE_PROFILING)
endif()

if(RG_PERF_PROFILE)
    if(NOT IDF_TARGET STREQUAL "esp32p4" OR RG_ENABLE_PROFILING)
        message(FATAL_ERROR "Lightweight profiling requires P4 and excludes function instrumentation")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RG_PERF_PROFILE=1)
endif()

if(RG_NESTOPIA_PROFILE OR RG_SNES_PROFILE)
    # Correlate slow emulation with audio delivery gaps in diagnostic builds.
    set_property(SOURCE drivers/audio/i2s.c APPEND PROPERTY COMPILE_DEFINITIONS RG_AUDIO_TIMING_PROFILE=1)
endif()

if(IDF_TARGET STREQUAL "esp32p4" AND CMAKE_PROJECT_NAME MATCHES "^(gbsp|psx)$")
    set_property(SOURCE drivers/audio/i2s.c APPEND PROPERTY COMPILE_DEFINITIONS RG_AUDIO_EMULATOR_BUFFER=1)
endif()

if(RG_PROJECT_VER)
    component_compile_options(-DRG_PROJECT_VER="${RG_PROJECT_VER}")
endif()

if(RG_BUILD_RELEASE)
    component_compile_options(-DRG_BUILD_RELEASE=1)
endif()

set(RG_BUILD_INFO "${RG_BUILD_TARGET}-${RG_BUILD_RELEASE} ${PROJECT_VER} SDK:${IDF_VER} ${IDF_TARGET}")
string(TIMESTAMP RG_BUILD_TIME "%s")

component_compile_options(-D${RG_BUILD_TARGET}=1)
component_compile_options(-DRG_PROJECT_APP="${RG_PROJECT_APP}")
component_compile_options(-DRG_BUILD_INFO="${RG_BUILD_INFO}")
component_compile_options(-DRG_BUILD_TIME=${RG_BUILD_TIME})

message(STATUS "RG_PROJECT_APP: ${RG_PROJECT_APP}")
message(STATUS "RG_PROJECT_VER: ${RG_PROJECT_VER}")
message(STATUS "RG_BUILD_INFO: ${RG_BUILD_INFO}")
