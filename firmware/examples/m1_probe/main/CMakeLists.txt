idf_component_register(SRCS "probe_main.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_driver_uart esp_timer esp_hw_support esp_system nvs_flash)
