idf_component_register(SRCS "cast_transport_tcp.c"
                    INCLUDE_DIRS "include"
                    PRIV_REQUIRES esp_wifi nvs_flash esp_event esp_netif cast_protocol)
