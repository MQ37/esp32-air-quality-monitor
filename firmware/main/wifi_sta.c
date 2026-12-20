/*
 * wifi_sta.c - Wi-Fi station mode with automatic reconnect.
 *
 * After a disconnect the next attempt waits 1 s, then 2, 4, ... up to 60 s.
 * The wait goes back to 1 s once an IP address is assigned. Everything runs in
 * ESP-IDF's event and esp_timer tasks, so the main loop is never blocked.
 */
#include "wifi_sta.h"

#include <inttypes.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"

#define NVS_NAMESPACE   "wifi"
#define HOSTNAME        "air-quality-monitor"
#define BACKOFF_MIN_MS  1000
#define BACKOFF_MAX_MS  60000

static const char *TAG = "WIFI";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static wifi_sta_state_t s_state = WIFI_STA_OFF;
static uint32_t s_ip;

/* Only touched from the default event loop task */
static uint32_t s_backoff_ms = BACKOFF_MIN_MS;
static esp_timer_handle_t s_retry_timer;

static void set_state(wifi_sta_state_t state, uint32_t ip)
{
    portENTER_CRITICAL(&s_lock);
    s_state = state;
    s_ip = ip;
    portEXIT_CRITICAL(&s_lock);
}

static void retry_cb(void *arg)
{
    (void)arg;
    esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev = data;
        set_state(WIFI_STA_CONNECTING, 0);
        if (!esp_timer_is_active(s_retry_timer)) {
            ESP_LOGW(TAG, "Disconnected (reason %u), retrying in %" PRIu32 " s",
                     ev->reason, s_backoff_ms / 1000);
            esp_timer_start_once(s_retry_timer, (uint64_t)s_backoff_ms * 1000);
            s_backoff_ms = (s_backoff_ms * 2 > BACKOFF_MAX_MS) ? BACKOFF_MAX_MS : s_backoff_ms * 2;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        s_backoff_ms = BACKOFF_MIN_MS;
        set_state(WIFI_STA_CONNECTED, ev->ip_info.ip.addr);
        ESP_LOGI(TAG, "Connected, IP " IPSTR, IP2STR(&ev->ip_info.ip));
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        set_state(WIFI_STA_CONNECTING, 0);
        ESP_LOGW(TAG, "Lost IP address");
    }
}

/* Read the credentials into cfg. The NVS strings include their terminating
 * NUL, so read into buffers one byte longer than the Wi-Fi config fields
 * (32-byte SSID, 64-byte passphrase/PSK). */
static bool load_credentials(wifi_config_t *cfg)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    char ssid[sizeof(cfg->sta.ssid) + 1];
    char pass[sizeof(cfg->sta.password) + 1];
    size_t ssid_len = sizeof(ssid);
    size_t pass_len = sizeof(pass);
    esp_err_t err = nvs_get_str(nvs, "ssid", ssid, &ssid_len);
    if (err == ESP_OK) {
        err = nvs_get_str(nvs, "password", pass, &pass_len);
    }
    nvs_close(nvs);
    if (err != ESP_OK || ssid_len <= 1) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGE(TAG, "Stored Wi-Fi credentials are unreadable or too long (%s)", esp_err_to_name(err));
        }
        return false;
    }
    memcpy(cfg->sta.ssid, ssid, ssid_len - 1);
    memcpy(cfg->sta.password, pass, pass_len - 1);
    memset(pass, 0, sizeof(pass));
    return true;
}

#define TRY(expr) do { \
        esp_err_t err_ = (expr); \
        if (err_ != ESP_OK) { \
            ESP_LOGE(TAG, "%s failed: %s", #expr, esp_err_to_name(err_)); \
            return false; \
        } \
    } while (0)

bool wifi_sta_start(void)
{
    wifi_config_t cfg = {0};
    if (!load_credentials(&cfg)) {
        ESP_LOGW(TAG, "No Wi-Fi credentials in NVS, Wi-Fi stays off (see README)");
        return false;
    }
    /* Refuse open and WEP networks that happen to use the same name */
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    TRY(esp_netif_init());
    TRY(esp_event_loop_create_default());
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    if (netif == NULL) {
        ESP_LOGE(TAG, "esp_netif_create_default_wifi_sta failed");
        return false;
    }
    TRY(esp_netif_set_hostname(netif, HOSTNAME));

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    TRY(esp_wifi_init(&init_cfg));
    /* The credentials already live in our own NVS keys; don't let the driver
     * keep a second copy. */
    TRY(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    const esp_timer_create_args_t retry_args = {
        .callback = retry_cb,
        .name = "wifi_retry",
    };
    TRY(esp_timer_create(&retry_args, &s_retry_timer));
    TRY(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    TRY(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));

    TRY(esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    memset(&cfg, 0, sizeof(cfg));
    set_state(WIFI_STA_CONNECTING, 0);
    esp_err_t err = esp_wifi_start();
    if (err != ESP_OK) {
        set_state(WIFI_STA_OFF, 0);
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "Wi-Fi started, connecting");
    return true;
}

void wifi_sta_get_status(wifi_sta_status_t *out)
{
    portENTER_CRITICAL(&s_lock);
    out->state = s_state;
    out->ip = s_ip;
    portEXIT_CRITICAL(&s_lock);

    out->rssi = 0;
    wifi_ap_record_t ap;
    if (out->state == WIFI_STA_CONNECTED && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        out->rssi = ap.rssi;
    }
}
