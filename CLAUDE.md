# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

Clocky — a desk clock firmware for ESP8266 (ESP12-F, board id `esp12e`), built with PlatformIO / Arduino framework. The source also has ESP32 branches (Wemos Lolin32), but `platformio.ini` defines no ESP32 environment. It syncs time over NTP with DST correction, drives a 128x32 SSD1306 OLED, chimes hourly and on a settable alarm via a piezo beeper, has a capacitive touch pad (no physical button) for stepping through its four display modes (desk clock → stock indexes → weather → sleep), shows the Dow / S&P 500 / Nasdaq in stock mode (fetched over HTTPS from Yahoo Finance), shows today's forecast with high/low in weather mode (Open-Meteo), and serves a custom web dashboard (via `ESPAsyncWebServer` + a JSON REST API, embedded HTML/CSS/JS) for Wi-Fi credentials, time zone, alarm, and OTA firmware updates.

## Commands

The web dashboard can be developed without hardware: `python3 tools/mock_server.py` (stdlib only) serves the real `INDEX_HTML`/`STYLE_CSS`/`APP_JS` by regex-extracting the raw-string literals (`R"HTML(...)HTML"`, `R"CSS(`, `R"JS(`) straight out of `src/web_assets.cpp`, and fakes the `/api/*` routes in memory, at `http://localhost:8080`. Keep those raw-string delimiters intact when editing `web_assets.cpp`, and mirror any new or changed `/api/*` route (or `/api/status` field) in the mock. `preview.html` at the repo root is a standalone static design mockup of the dashboard, not served by the firmware.

OTA updates (via ElegantOTA) can be pushed from the web UI at `http://clocky.local/update` once the device is on Wi-Fi, instead of a serial upload.

## Architecture

Module notes live next to the code: `src/CLAUDE.md` (firmware modules, saved settings) and `lib/TouchPad/CLAUDE.md` (touch pad and its tuning tools). Read the matching one before changing that code, and read the TouchPad one before using or changing `tools/touch_*`.

`DEBUG_ESP_OOM` and the IRAM/2nd-heap MMU option are required build flags on ESP8266 when using `AsyncWebServer` — see the `#error`/`#warning` guards at the top of `Clocky.cpp` and the corresponding `build_flags` in `platformio.ini`.

## Hardware testing rules

- Clocky's piezo resonates around 1.9 kHz; keep alarm tunes within `BEEPER_MIN_HZ`–`BEEPER_MAX_HZ` (1350–3000 Hz, in `src/config.h`).

## Repository layout note

`hardware/` holds the KiCad PCB project (`Clocky.kicad_sch`/`.kicad_pcb`, a project-local footprint library `Clocky.pretty/`, logo artwork) and JLCPCB fab outputs under `hardware/manufacturing/jlcpcb/` (gerbers, BOM, and `JLCPCB-fabrication-instructions.md` with the order-form settings for the current board rev); keep the pin assignments in `src/config.h` consistent with the schematic.
