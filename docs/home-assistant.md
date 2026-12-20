# Home Assistant

The monitor doesn't push anything. Home Assistant polls `GET /api/v1/state` with its [RESTful integration](https://www.home-assistant.io/integrations/rest/), so you need no MQTT broker and no custom component.

1. Give the monitor a fixed address: a DHCP reservation for its MAC address on your router is easiest. The IP is shown in the top-right corner of the screen and in the serial log (`WIFI: Connected, IP ...`). Home Assistant must be able to reach that IP on port 80.
2. Paste the block below into `configuration.yaml` (or a package file), replace `DEVICE_IP` and restart Home Assistant.

```yaml
rest:
  - resource: http://DEVICE_IP/api/v1/state
    scan_interval: 30
    timeout: 5
    sensor:
      # The four values on the display (25-second averages)
      - name: "Air monitor temperature"
        unique_id: air_monitor_temperature
        value_template: "{{ value_json.temperature_c }}"
        availability: "{{ value_json.temperature_c is not none }}"
        device_class: temperature
        unit_of_measurement: "°C"
        state_class: measurement
      - name: "Air monitor humidity"
        unique_id: air_monitor_humidity
        value_template: "{{ value_json.humidity_pct }}"
        availability: "{{ value_json.humidity_pct is not none }}"
        device_class: humidity
        unit_of_measurement: "%"
        state_class: measurement
      - name: "Air monitor eCO2"
        unique_id: air_monitor_eco2
        value_template: "{{ value_json.eco2_ppm }}"
        availability: "{{ value_json.eco2_ppm is not none }}"
        device_class: carbon_dioxide
        unit_of_measurement: "ppm"
        state_class: measurement
      - name: "Air monitor TVOC"
        unique_id: air_monitor_tvoc
        value_template: "{{ value_json.tvoc_ppb }}"
        availability: "{{ value_json.tvoc_ppb is not none }}"
        device_class: volatile_organic_compounds_parts
        unit_of_measurement: "ppb"
        state_class: measurement

      # Extra readings that are not on the display
      - name: "Air monitor pressure"
        unique_id: air_monitor_pressure
        value_template: "{{ value_json.pressure_hpa }}"
        availability: "{{ value_json.pressure_hpa is not none }}"
        device_class: atmospheric_pressure
        unit_of_measurement: "hPa"
        state_class: measurement
      - name: "Air monitor ENS160 air quality index"
        unique_id: air_monitor_ens160_aqi
        # UBA scale: 1 (excellent) to 5 (unhealthy)
        value_template: "{{ value_json.sensors.ens160.aqi_uba }}"
        availability: "{{ value_json.sensors.ens160.aqi_uba is not none }}"
        state_class: measurement

      # Diagnostics
      - name: "Air monitor case temperature"
        unique_id: air_monitor_case_temperature
        # Raw BME680 reading before the self-heating correction; compare it
        # with a thermometer to choose TEMP_OFFSET_C
        value_template: "{{ value_json.sensors.bme680.temperature_c }}"
        availability: "{{ value_json.sensors.bme680.temperature_c is not none }}"
        device_class: temperature
        unit_of_measurement: "°C"
        state_class: measurement
      - name: "Air monitor eCO2 source"
        unique_id: air_monitor_eco2_source
        # ens160, or ccs811 while the ENS160 has no reading
        value_template: "{{ value_json.eco2_source }}"
        availability: "{{ value_json.eco2_source is not none }}"
      - name: "Air monitor CCS811 eCO2"
        unique_id: air_monitor_ccs811_eco2
        # The CCS811's own estimate, for comparison. No device_class, so it
        # isn't mistaken for the main eCO2 reading.
        value_template: "{{ value_json.sensors.ccs811.eco2_ppm }}"
        availability: "{{ value_json.sensors.ccs811.eco2_ppm is not none }}"
        unit_of_measurement: "ppm"
        state_class: measurement
      - name: "Air monitor CCS811 status"
        unique_id: air_monitor_ccs811_status
        value_template: "{{ value_json.sensors.ccs811.status }}"
      - name: "Air monitor ENS160 status"
        unique_id: air_monitor_ens160_status
        value_template: "{{ value_json.sensors.ens160.status }}"
      - name: "Air monitor Wi-Fi signal"
        unique_id: air_monitor_wifi_rssi
        value_template: "{{ value_json.wifi.rssi_dbm }}"
        availability: "{{ value_json.wifi.rssi_dbm is not none }}"
        device_class: signal_strength
        unit_of_measurement: "dBm"
        state_class: measurement
      - name: "Air monitor uptime"
        unique_id: air_monitor_uptime
        value_template: "{{ value_json.uptime_s }}"
        device_class: duration
        unit_of_measurement: "s"
      - name: "Air monitor firmware"
        unique_id: air_monitor_firmware
        value_template: "{{ value_json.firmware_version }}"
```

Notes:

- **Warm-up.** Right after power-on `eco2_ppm` and `tvoc_ppb` are `null`, so those sensors show as unavailable instead of 0. The `status` sensors say `warming` while the gas sensors report that they aren't accurate yet. See [What it measures](../README.md#what-it-measures) for how long that takes.
- **eCO2 is an estimate**, not a real CO2 measurement, and the temperature is corrected for the warm case with a fixed offset. Both caveats from the README apply here too.
- **eCO2 source.** Since firmware 0.4.0, eCO2 comes from the ENS160 instead of the CCS811, so the eCO2 history steps at the update. The two sensors' estimates differ, and the CCS811's starts over at 400 ppm after it restarts.
- **Polling.** The sensors are read every 5 seconds and averaged over 25 seconds, so polling more often than every 10–30 seconds gains nothing.
