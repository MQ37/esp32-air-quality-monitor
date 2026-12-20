/*
 * wifi_sta.h - Wi-Fi station mode with automatic reconnect.
 *
 * Credentials are read from NVS (namespace "wifi", string keys "ssid" and
 * "password"), written once over serial; see the README. Without them Wi-Fi
 * stays off and the rest of the firmware runs as before.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    WIFI_STA_OFF,         /* no credentials, or Wi-Fi failed to start */
    WIFI_STA_CONNECTING,  /* not associated yet, or waiting to retry */
    WIFI_STA_CONNECTED,   /* associated and holding an IPv4 address */
} wifi_sta_state_t;

typedef struct {
    wifi_sta_state_t state;
    uint32_t ip;          /* IPv4 address in network byte order, 0 if none */
    int8_t rssi;          /* dBm, 0 if not connected */
} wifi_sta_status_t;

/* Start Wi-Fi if credentials are stored. Returns true if it started.
 * Requires nvs_flash_init() first. */
bool wifi_sta_start(void);

/* Current state; safe to call from any task. */
void wifi_sta_get_status(wifi_sta_status_t *out);
