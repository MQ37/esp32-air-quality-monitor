#ifndef UI_AIR_QUALITY_H
#define UI_AIR_QUALITY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Build the four-card air-quality screen
 */
void ui_air_quality_init(void);

/**
 * @brief Update UI with real sensor data
 *
 * @param temp Temperature in °C
 * @param humi Humidity in %
 * @param eco2 Equivalent CO2 in ppm
 * @param tvoc Total VOC in ppb
 */
void ui_air_quality_update(float temp, float humi, uint16_t eco2, uint16_t tvoc);

/**
 * @brief Show the Wi-Fi indicator in the top-right corner
 *
 * @param text      Text after the Wi-Fi symbol (e.g. the IP address), or NULL to hide it
 * @param connected White when connected, grey otherwise
 */
void ui_air_quality_set_wifi(const char * text, bool connected);

#ifdef __cplusplus
} /*extern "C"*/
#endif

#endif /*UI_AIR_QUALITY_H*/
