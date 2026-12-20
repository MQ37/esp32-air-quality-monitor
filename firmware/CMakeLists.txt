# ESP-IDF project: ESP32 air-quality monitor
# Build with ESP-IDF v5.5.x:  idf.py set-target esp32 && idf.py build
cmake_minimum_required(VERSION 3.16)

# Reported as firmware_version by GET /api/v1/state
set(PROJECT_VER "0.3.1")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32-air-quality-monitor)
