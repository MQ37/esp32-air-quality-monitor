/*
 * http_api.c - read-only HTTP endpoint: GET /api/v1/state returns JSON.
 *
 * Kept small and bounded: one URI, at most two open connections (the least
 * recently used one is closed when a third arrives), 3 s socket timeouts and a
 * fixed-size response buffer. There are no write endpoints.
 */
#include "http_api.h"

#include <math.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include "wifi_sta.h"

#define RESPONSE_MAX  1024

static const char *TAG = "HTTP";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static aq_snapshot_t s_snap;

void http_api_publish(const aq_snapshot_t *snap)
{
    portENTER_CRITICAL(&s_lock);
    s_snap = *snap;
    portEXIT_CRITICAL(&s_lock);
}

static const char *status_name(sensor_status_t s)
{
    switch (s) {
    case SENSOR_OK:      return "ok";
    case SENSOR_WARMING: return "warming";
    case SENSOR_ERROR:   return "error";
    default:             return "absent";
    }
}

/* One decimal place, or null when there is no value */
static void add_decimal(cJSON *obj, const char *key, bool have, float value)
{
    if (have) {
        cJSON_AddNumberToObject(obj, key, round((double)value * 10.0) / 10.0);
    } else {
        cJSON_AddNullToObject(obj, key);
    }
}

static void add_int(cJSON *obj, const char *key, bool have, int value)
{
    if (have) {
        cJSON_AddNumberToObject(obj, key, value);
    } else {
        cJSON_AddNullToObject(obj, key);
    }
}

static esp_err_t state_get(httpd_req_t *req)
{
    /* The server runs handlers one at a time in its own task, so a static
     * buffer is safe and keeps the handler's stack small. */
    static char body[RESPONSE_MAX];

    aq_snapshot_t s;
    portENTER_CRITICAL(&s_lock);
    s = s_snap;
    portEXIT_CRITICAL(&s_lock);

    wifi_sta_status_t wifi;
    wifi_sta_get_status(&wifi);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, NULL);
    }

    cJSON_AddStringToObject(root, "firmware_version", esp_app_get_description()->version);
    cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(root, "samples_in_average", s.samples);

    /* The values shown on the display */
    bool have_bme = s.samples > 0;
    add_decimal(root, "temperature_c", have_bme, s.temperature_c);
    add_decimal(root, "humidity_pct", have_bme, s.humidity_pct);
    add_decimal(root, "pressure_hpa", have_bme, s.pressure_hpa);
    add_int(root, "eco2_ppm", s.eco2_ppm > 0, s.eco2_ppm);
    if (s.eco2_source != NULL) {
        cJSON_AddStringToObject(root, "eco2_source", s.eco2_source);
    } else {
        cJSON_AddNullToObject(root, "eco2_source");
    }
    add_int(root, "tvoc_ppb", s.tvoc_ppb > 0, s.tvoc_ppb);

    /* Per-sensor status and the latest raw readings */
    cJSON *sensors = cJSON_AddObjectToObject(root, "sensors");
    cJSON *bme = cJSON_AddObjectToObject(sensors, "bme680");
    cJSON_AddStringToObject(bme, "status", status_name(s.bme680));
    add_decimal(bme, "temperature_c", have_bme, s.bme680_temperature_c);
    add_decimal(bme, "humidity_pct", have_bme, s.bme680_humidity_pct);
    cJSON_AddNumberToObject(bme, "temperature_offset_c", round((double)s.temperature_offset_c * 10.0) / 10.0);

    bool ccs_read = s.ccs811 == SENSOR_OK || s.ccs811 == SENSOR_WARMING;
    cJSON *ccs = cJSON_AddObjectToObject(sensors, "ccs811");
    cJSON_AddStringToObject(ccs, "status", status_name(s.ccs811));
    add_int(ccs, "eco2_ppm", ccs_read, s.ccs811_eco2_ppm);
    add_int(ccs, "tvoc_ppb", ccs_read, s.ccs811_tvoc_ppb);

    bool ens_read = s.ens160 == SENSOR_OK || s.ens160 == SENSOR_WARMING;
    cJSON *ens = cJSON_AddObjectToObject(sensors, "ens160");
    cJSON_AddStringToObject(ens, "status", status_name(s.ens160));
    add_int(ens, "eco2_ppm", ens_read, s.ens160_eco2_ppm);
    add_int(ens, "tvoc_ppb", ens_read, s.ens160_tvoc_ppb);
    add_int(ens, "aqi_uba", ens_read && s.ens160_aqi > 0, s.ens160_aqi);

    cJSON *net = cJSON_AddObjectToObject(root, "wifi");
    bool connected = wifi.state == WIFI_STA_CONNECTED;
    add_int(net, "rssi_dbm", connected && wifi.rssi != 0, wifi.rssi);
    if (connected) {
        char ip[16];
        esp_ip4_addr_t addr = { .addr = wifi.ip };
        cJSON_AddStringToObject(net, "ip", esp_ip4addr_ntoa(&addr, ip, sizeof(ip)));
    } else {
        cJSON_AddNullToObject(net, "ip");
    }
    cJSON_AddNumberToObject(root, "free_heap_bytes", esp_get_free_heap_size());

    bool printed = cJSON_PrintPreallocated(root, body, sizeof(body), false);
    cJSON_Delete(root);
    if (!printed) {
        ESP_LOGE(TAG, "Response does not fit in %d bytes", RESPONSE_MAX);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, NULL);
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

bool http_api_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 2;
    cfg.backlog_conn = 2;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 1;
    cfg.recv_wait_timeout = 3;
    cfg.send_wait_timeout = 3;

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return false;
    }

    static const httpd_uri_t state_uri = {
        .uri = "/api/v1/state",
        .method = HTTP_GET,
        .handler = state_get,
    };
    err = httpd_register_uri_handler(server, &state_uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Registering /api/v1/state failed: %s", esp_err_to_name(err));
        httpd_stop(server);
        return false;
    }
    ESP_LOGI(TAG, "Serving GET /api/v1/state on port %d", cfg.server_port);
    return true;
}
