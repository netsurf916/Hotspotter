idf_component_register(
    SRCS
        "hotspotter.c"
        "firmware_identity.c"
        "apps/ota/ota_catalog.c"
        "services/update/ota_acquisition.c"
        "services/update/ota_boot.c"
        "services/update/ota_installer.c"
    INCLUDE_DIRS
        "."
        "apps/ota"
        "services/update"
    REQUIRES
        app_update
        esp_http_client
        mbedtls
        json
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
