idf_component_register(SRCS "cast_transport_espnow.c"
                    INCLUDE_DIRS "include"
                    PRIV_REQUIRES esp_wifi cast_protocol nvs_flash esp_event)
