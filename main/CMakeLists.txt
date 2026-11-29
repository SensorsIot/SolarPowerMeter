idf_component_register(SRCS "main.c" "measurement.c" "portal.c" "dashboard.c"
                       PRIV_REQUIRES esp_driver_gpio esp_driver_i2c esp_event esp_http_server
                                     esp_netif esp_wifi log lwip nvs_flash
                       EMBED_TXTFILES "portal.html" "dashboard.html"
                       EMBED_FILES "favicon.png")
