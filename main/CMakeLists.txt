# The OTA signature check trusts only the committed release public key, embedded at build time
# as release_public_key.h in the component's build directory.
set(RELEASE_KEY_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../tools/release-signing-public-key.pem")
set(RELEASE_KEY_GENERATOR "${CMAKE_CURRENT_LIST_DIR}/../tools/generate_release_key.py")
set(RELEASE_KEY_HEADER "${CMAKE_CURRENT_BINARY_DIR}/release_public_key.h")

if(NOT CMAKE_SCRIPT_MODE_FILE)
    set_property(
        DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${RELEASE_KEY_SOURCE}"
        "${RELEASE_KEY_GENERATOR}"
    )
    idf_build_get_property(RELEASE_KEY_PYTHON PYTHON)
    execute_process(
        COMMAND "${RELEASE_KEY_PYTHON}"
            "${RELEASE_KEY_GENERATOR}"
            "${RELEASE_KEY_SOURCE}"
            "${RELEASE_KEY_HEADER}"
        RESULT_VARIABLE RELEASE_KEY_RESULT
    )
    if(NOT RELEASE_KEY_RESULT EQUAL 0)
        message(FATAL_ERROR "Failed to embed the Hotspotter release public key")
    endif()
endif()

idf_component_register(
    SRCS
        "hotspotter.c"
        "firmware_identity.c"
        "platform.c"
        "serial_commands.c"
        "apps/ota/ota_catalog.c"
        "bsp/bsp.c"
        "bsp/i2c.c"
        "bsp/spi.c"
        "core/event.c"
        "services/characterization/characterization_service.c"
        "services/characterization/characterization_history.c"
        "services/characterization/characterization_grouping.c"
        "services/characterization/sightings.c"
        "services/capture/capture_service.c"
        "services/connectivity/connectivity_probe.c"
        "services/connectivity/connectivity_service.c"
        "services/connectivity/gateway_probe.c"
        "services/connectivity/ntp_observe.c"
        "services/control/serial_control.c"
        "services/display/display.c"
        "services/display/display_idle.c"
        "services/gps/gps.c"
        "services/home/home_service.c"
        "services/location/breadcrumbs.c"
        "services/lora/lora_decode.c"
        "services/lora/lora_service.c"
        "services/lora/sx1262.c"
        "services/memory/memory.c"
        "services/input/gesture.c"
        "services/input/input.c"
        "services/input/keyboard.c"
        "services/input/touch.c"
        "services/power/battery.c"
        "services/profile/profile_service.c"
        "services/storage/log_writer.c"
        "services/storage/persistent_store.c"
        "services/storage/sd_crypt.c"
        "services/storage/sd_volume.c"
        "services/storage/storage.c"
        "services/time/time_service.c"
        "services/update/ota_acquisition.c"
        "services/update/ota_boot.c"
        "services/update/ota_installer.c"
        "services/update/ota_signature.c"
        "services/update/ota_signed_metadata.c"
        "services/update/update_service.c"
        "services/upload/upload_record.c"
        "services/upload/upload_service.c"
        "services/wireless/oui_database.c"
        "services/wireless/wifi_service.c"
        "ui/lvgl_port.c"
        "ui/text.c"
        "ui/ui_model.c"
        "ui/ui_shell.c"
        "ui/ui_theme.c"
        "ui/view_capture.c"
        "ui/view_hotspots.c"
        "ui/view_lora.c"
        "ui/view_nearby.c"
        "ui/view_sync.c"
        "ui/view_system.c"
    INCLUDE_DIRS
        "."
        "apps/ota"
        "services/storage"
        "services/update"
        "${CMAKE_CURRENT_BINARY_DIR}"
    PRIV_REQUIRES
        lwip
        mbedtls
    REQUIRES
        app_update
        esp_adc
        esp_driver_usb_serial_jtag
        esp_psram
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_spi
        esp_driver_uart
        esp_event
        esp_http_client
        esp_lcd
        esp_netif
        esp_timer
        esp_wifi
        fatfs
        nvs_flash
        sdmmc
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
