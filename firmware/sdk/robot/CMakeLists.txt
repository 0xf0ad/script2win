# The participant SDK as an ESP-IDF component. A project uses it by adding
# firmware/sdk to EXTRA_COMPONENT_DIRS and "robot" to its REQUIRES.
idf_component_register(SRCS "robot.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_uart)
