idf_component_register(SRCS "main.c"
                    INCLUDE_DIRS "."
                    REQUIRES cast_transport_espnow cast_protocol sdcard_driver camera_driver)
