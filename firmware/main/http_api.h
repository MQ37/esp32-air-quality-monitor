/*
 * http_api.h - read-only HTTP endpoint: GET /api/v1/state returns JSON.
 *
 * The main loop publishes a snapshot after every sensor cycle; the HTTP server
 * task only reads the latest copy, so it never touches the sensors or LVGL.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SENSOR_ABSENT,   /* failed to initialize at boot */
    SENSOR_OK,
    SENSOR_WARMING,  /* readable, but the sensor says it is not accurate yet */
    SENSOR_ERROR,    /* last read failed */
} sensor_status_t;

typedef struct {
    uint8_t samples;          /* readings in the averages below; 0 = none yet */

    /* BME680. Temperature and humidity are the averages shown on screen. */
    sensor_status_t bme680;
    float temperature_c;
    float humidity_pct;
    float pressure_hpa;       /* latest reading */
    float bme680_temperature_c;  /* latest raw reading inside the case */
    float bme680_humidity_pct;
    float temperature_offset_c;  /* subtracted for the case's self-heating */

    /* eCO2 shown on screen: average from the ENS160, or from the CCS811 while
     * the ENS160 has no reading. 0 = no data yet. */
    uint16_t eco2_ppm;
    const char *eco2_source;  /* "ens160", "ccs811" or NULL */

    /* CCS811 */
    sensor_status_t ccs811;
    uint16_t ccs811_eco2_ppm; /* latest raw readings */
    uint16_t ccs811_tvoc_ppb;

    /* ENS160. tvoc_ppb is the average shown on screen, 0 = no data yet. */
    sensor_status_t ens160;
    uint16_t tvoc_ppb;
    uint16_t ens160_eco2_ppm; /* latest raw readings */
    uint16_t ens160_tvoc_ppb;
    uint8_t ens160_aqi;       /* UBA air quality index 1-5, 0 = none */
} aq_snapshot_t;

/* Replace the snapshot served by the endpoint. Safe to call from any task. */
void http_api_publish(const aq_snapshot_t *snap);

/* Start the HTTP server on port 80. Returns true on success. */
bool http_api_start(void);
