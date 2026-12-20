idf_component_register(
    SRCS "main.c"
         "i2c_bus.c"
         "lvgl_port.c"
         "ui_air_quality.c"
         "bme680_driver.c"
         "ccs811_driver.c"
         "ens160_driver.c"
         "wifi_sta.c"
         "http_api.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver esp_timer nvs_flash lvgl lvgl_esp32_drivers bme68x sciosense_ens160
                  esp_wifi esp_netif esp_event esp_http_server esp_app_format json)
