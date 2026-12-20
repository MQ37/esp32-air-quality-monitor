/*
 * ESP32 air-quality monitor
 *
 * Reads three I2C sensors every 5 seconds and shows a moving average of the
 * last 5 readings on the display:
 *   - BME680: temperature + humidity (also used to compensate the gas sensors)
 *   - CCS811: eCO2
 *   - ENS160: TVOC
 *
 * If Wi-Fi credentials are stored in NVS, it also joins the network and serves
 * the readings as JSON at GET /api/v1/state.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs_flash.h"

#include "bme680_driver.h"
#include "ccs811_driver.h"
#include "ens160_driver.h"
#include "http_api.h"
#include "i2c_bus.h"
#include "lvgl_port.h"
#include "pins.h"
#include "ui_air_quality.h"
#include "wifi_sta.h"

#define LOOP_PERIOD_MS     10
#define SENSOR_PERIOD_MS   5000
#define WIFI_UI_PERIOD_MS  1000
#define SCREEN_TIMEOUT_MS  30000  /* backlight off after 30 s without a touch */
#define AVG_SAMPLES        5      /* 5 samples x 5 s = 25 s moving average */

/* The ESP32 and the backlight warm the closed case, so the BME680 reads high.
 * This is subtracted from its temperature before display. Measured on my
 * monitor against a mercury thermometer (26.5 vs 20.1 C, screen mostly off,
 * Wi-Fi on); set it to 0 to see the raw reading and calibrate your own. */
#define TEMP_OFFSET_C      6.4f

/* The screen timeout switches the backlight GPIO directly, which only works
 * while the display driver uses it as a plain on/off pin (not PWM). */
#if !CONFIG_LV_DISP_BACKLIGHT_SWITCH
#error "Screen timeout needs CONFIG_LV_DISP_BACKLIGHT_SWITCH=y"
#endif

static const char *TAG = "MAIN";

/* Set at boot; a sensor that failed to initialize is reported as "absent" */
static bool s_bme_present;
static bool s_ens_present;
static bool s_ccs_present;

static void init_nvs(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
}

static void init_sensors(void)
{
    i2c_bus_init();
    i2c_bus_scan();

    s_bme_present = bme680_init_sensor() == 0;
    if (!s_bme_present) {
        ESP_LOGE(TAG, "BME680 initialization failed!");
    } else {
        ESP_LOGI(TAG, "BME680 ready");
    }

    s_ens_present = ens160_init_sensor() == 0;
    if (!s_ens_present) {
        ESP_LOGE(TAG, "ENS160 initialization failed!");
    } else {
        ESP_LOGI(TAG, "ENS160 ready");
    }

    s_ccs_present = ccs811_init_sensor() == 0;
    if (!s_ccs_present) {
        ESP_LOGE(TAG, "CCS811 initialization failed!");
    } else {
        ESP_LOGI(TAG, "CCS811 ready");
    }
}

/* Saturation vapour pressure over water in hPa (Magnus formula) */
static float saturation_vp(float temp_c)
{
    return 6.112f * expf(17.62f * temp_c / (243.12f + temp_c));
}

/* Turn the reading inside the warm case into room values. The air in the case
 * holds the same amount of water as the room air, so the relative humidity is
 * recomputed for the lower room temperature. */
static void room_conditions(float case_temp, float case_humi, float *room_temp, float *room_humi)
{
    *room_temp = case_temp - TEMP_OFFSET_C;
    float humi = case_humi * saturation_vp(case_temp) / saturation_vp(*room_temp);
    *room_humi = (humi > 100.0f) ? 100.0f : humi;
}

/* driver result: 0 = ok, 1 = warming up, -1 = error */
static sensor_status_t sensor_status(bool present, int8_t result)
{
    if (!present) {
        return SENSOR_ABSENT;
    }
    if (result == 0) {
        return SENSOR_OK;
    }
    return (result == 1) ? SENSOR_WARMING : SENSOR_ERROR;
}

/* Switch the backlight off after SCREEN_TIMEOUT_MS without a touch and back
 * on at the next touch. LVGL records the time of the last touch. */
static void update_backlight(void)
{
    static bool on = true;
    bool want_on = lv_disp_get_inactive_time(NULL) < SCREEN_TIMEOUT_MS;
    if (want_on != on) {
        on = want_on;
        gpio_set_level(PIN_LCD_BACKLIGHT, on);
        ESP_LOGI(TAG, "Screen %s", on ? "on (touch)" : "off (no touch)");
    }
}

/* Refresh the on-screen Wi-Fi indicator when the state or IP changes */
static void update_wifi_indicator(void)
{
    static wifi_sta_state_t shown_state = WIFI_STA_OFF;
    static uint32_t shown_ip = 0;

    wifi_sta_status_t wifi;
    wifi_sta_get_status(&wifi);
    if (wifi.state == shown_state && wifi.ip == shown_ip) {
        return;
    }
    shown_state = wifi.state;
    shown_ip = wifi.ip;

    if (wifi.state == WIFI_STA_CONNECTED) {
        char ip[16];
        esp_ip4_addr_t addr = { .addr = wifi.ip };
        ui_air_quality_set_wifi(esp_ip4addr_ntoa(&addr, ip, sizeof(ip)), true);
    } else if (wifi.state == WIFI_STA_CONNECTING) {
        ui_air_quality_set_wifi("...", false);
    } else {
        ui_air_quality_set_wifi(NULL, false);
    }
}

void app_main(void)
{
    // Switch the backlight on right away so the panel is visibly alive while
    // the sensors initialize (the display driver also drives this pin later).
    gpio_reset_pin(PIN_LCD_BACKLIGHT);
    gpio_set_direction(PIN_LCD_BACKLIGHT, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_LCD_BACKLIGHT, 1);

    init_nvs();
    init_sensors();

    lvgl_port_init();
    // The touch driver logs every sample at info level; keep the log readable
    esp_log_level_set("XPT2046", ESP_LOG_WARN);
    ui_air_quality_init();

    // Wi-Fi and the HTTP endpoint are optional: without stored credentials
    // (or if either fails to start) the monitor works as a standalone display.
    if (wifi_sta_start()) {
        http_api_start();
    }
    ESP_LOGI(TAG, "UI created, entering main loop");

    bme680_data_t bme_data = {0};
    ens160_data_t ens_data = {0};
    ccs811_data_t ccs_data = {0};
    uint32_t loop_count = 0;

    // Moving-average ring buffers
    float temp_history[AVG_SAMPLES] = {0};
    float humi_history[AVG_SAMPLES] = {0};
    uint16_t eco2_history[AVG_SAMPLES] = {0};
    uint16_t tvoc_history[AVG_SAMPLES] = {0};
    uint8_t history_index = 0;
    uint8_t history_count = 0;
    const char *eco2_avg_src = NULL;  /* sensor the eCO2 history came from */

    // Latest values for the HTTP endpoint
    aq_snapshot_t snap = { .temperature_offset_c = TEMP_OFFSET_C };

    while (1) {
        lv_timer_handler();
        update_backlight();

        if (loop_count % (WIFI_UI_PERIOD_MS / LOOP_PERIOD_MS) == 0) {
            update_wifi_indicator();
        }

        if (loop_count % (SENSOR_PERIOD_MS / LOOP_PERIOD_MS) == 0) {
            bool bme_ok = false;
            bool ens_ok = false;
            bool ccs_ok = false;

            // BME680: temperature & humidity, then pass them on as
            // compensation data to both gas sensors. The gas sensors sit in
            // the same warm case, so they get the uncorrected values.
            if (bme680_trigger_measurement() == 0) {
                if (bme680_read_data(&bme_data) == 0 && bme_data.valid) {
                    bme_ok = true;
                    ens160_set_compensation(bme_data.temperature, bme_data.humidity);
                    ccs811_set_environment(bme_data.temperature, bme_data.humidity);
                }
            }

            // ENS160 -> TVOC. Returns 0 = ok, 1 = warming up, -1 = error.
            int8_t ens_result = ens160_read_data(&ens_data);
            if (ens_result >= 0 && ens_data.valid) {
                ens_ok = true;
            }
            // During warm-up the values are readable but not yet reliable;
            // they are still shown if they look plausible.
            bool ens_warmup = (ens_result == 1);

            // CCS811 -> eCO2 when the ENS160 has none
            int8_t ccs_result = ccs811_read_data(&ccs_data);
            if (ccs_result == 0 && ccs_data.valid) {
                ccs_ok = true;
            }

            ESP_LOGD(TAG, "ENS160: result=%d valid=%d eCO2=%u TVOC=%u AQI=%u | CCS811: result=%d valid=%d eCO2=%u TVOC=%u",
                     ens_result, ens_data.valid, ens_data.eco2, ens_data.tvoc, ens_data.aqi,
                     ccs_result, ccs_data.valid, ccs_data.eco2, ccs_data.tvoc);

            if (bme_ok) {
                // A value of 0 tells the UI "no data yet" and it shows "Warming".
                uint16_t eco2_raw = 0;
                uint16_t tvoc_raw = 0;
                const char *eco2_src = NULL;

                // eCO2 comes from the ENS160. The CCS811 starts its scale over
                // at 400 ppm whenever it restarts, whatever the air is like, so
                // it is only used while the ENS160 has no reading.
                if ((ens_ok || ens_warmup) && ens_data.eco2 > 0) {
                    eco2_raw = ens_data.eco2;
                    eco2_src = "ens160";
                } else if (ccs_ok && ccs_data.eco2 > 0) {
                    eco2_raw = ccs_data.eco2;
                    eco2_src = "ccs811";
                }
                // The two sensors' eCO2 values aren't comparable, so the
                // average starts over when the source changes.
                if (eco2_src != NULL && eco2_src != eco2_avg_src) {
                    memset(eco2_history, 0, sizeof(eco2_history));
                    eco2_avg_src = eco2_src;
                }
                if ((ens_ok || ens_warmup) && ens_data.tvoc > 0 && ens_data.tvoc <= 10000) {
                    tvoc_raw = ens_data.tvoc;
                }

                float room_temp;
                float room_humi;
                room_conditions(bme_data.temperature, bme_data.humidity, &room_temp, &room_humi);
                temp_history[history_index] = room_temp;
                humi_history[history_index] = room_humi;
                eco2_history[history_index] = eco2_raw;
                tvoc_history[history_index] = tvoc_raw;
                history_index = (history_index + 1) % AVG_SAMPLES;
                if (history_count < AVG_SAMPLES) {
                    history_count++;
                }

                // eCO2/TVOC slots holding 0 ("no data yet") are left out of
                // their averages, so the first real readings after warm-up
                // aren't pulled down towards 0.
                float temp_avg = 0;
                float humi_avg = 0;
                uint32_t eco2_sum = 0;
                uint32_t tvoc_sum = 0;
                uint8_t eco2_n = 0;
                uint8_t tvoc_n = 0;
                for (uint8_t i = 0; i < history_count; i++) {
                    temp_avg += temp_history[i];
                    humi_avg += humi_history[i];
                    if (eco2_history[i] > 0) {
                        eco2_sum += eco2_history[i];
                        eco2_n++;
                    }
                    if (tvoc_history[i] > 0) {
                        tvoc_sum += tvoc_history[i];
                        tvoc_n++;
                    }
                }
                temp_avg /= history_count;
                humi_avg /= history_count;
                uint16_t eco2_avg = eco2_n ? eco2_sum / eco2_n : 0;
                uint16_t tvoc_avg = tvoc_n ? tvoc_sum / tvoc_n : 0;

                ui_air_quality_update(temp_avg, humi_avg, eco2_avg, tvoc_avg);

                snap.samples = history_count;
                snap.temperature_c = temp_avg;
                snap.humidity_pct = humi_avg;
                snap.pressure_hpa = bme_data.pressure;
                snap.bme680_temperature_c = bme_data.temperature;
                snap.bme680_humidity_pct = bme_data.humidity;
                snap.eco2_ppm = eco2_avg;
                snap.eco2_source = eco2_avg ? eco2_avg_src : NULL;
                snap.tvoc_ppb = tvoc_avg;

                ESP_LOGI(TAG, "Avg over %u samples: %.1f C, %.1f %% | eCO2 %u ppm (%s) | TVOC %u ppb (ENS160)",
                         history_count, temp_avg, humi_avg, eco2_avg,
                         eco2_avg ? eco2_avg_src : "none", tvoc_avg);
                if (eco2_raw == 0) {
                    ESP_LOGW(TAG, "eCO2 warming up (ENS160: %u ppm, CCS811: %u ppm)", ens_data.eco2, ccs_data.eco2);
                }
                if (tvoc_raw == 0) {
                    ESP_LOGW(TAG, "TVOC warming up (ENS160: %u ppb)", ens_data.tvoc);
                }
            }

            snap.bme680 = s_bme_present ? (bme_ok ? SENSOR_OK : SENSOR_ERROR) : SENSOR_ABSENT;
            snap.ccs811 = sensor_status(s_ccs_present, ccs_result);
            snap.ccs811_eco2_ppm = ccs_data.eco2;
            snap.ccs811_tvoc_ppb = ccs_data.tvoc;
            snap.ens160 = sensor_status(s_ens_present, ens_result);
            snap.ens160_eco2_ppm = ens_data.eco2;
            snap.ens160_tvoc_ppb = ens_data.tvoc;
            snap.ens160_aqi = ens_data.aqi;
            http_api_publish(&snap);
        }
        loop_count++;

        vTaskDelay(pdMS_TO_TICKS(LOOP_PERIOD_MS));
    }
}
