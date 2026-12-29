# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

The source has ESP32 branches, but `platformio.ini` defines no ESP32 environment.

## Commands

The web dashboard can be developed without hardware: `python3 tools/mock_server.py` (stdlib only) serves the real `INDEX_HTML`/`STYLE_CSS`/`APP_JS` by regex-extracting the raw-string literals (`R"HTML(...)HTML"`, `R"CSS(`, `R"JS(`) straight out of `src/web_assets.cpp`, and fakes the `/api/*` routes in memory, at `http://localhost:8080`. Keep those raw-string delimiters intact when editing `web_assets.cpp`, and mirror any new or changed `/api/*` route (or `/api/status` field) in the mock. `preview.html` at the repo root is a standalone static design mockup of the dashboard, not served by the firmware.

## Architecture

Module notes live next to the code: `src/CLAUDE.md` (firmware modules, saved settings) and `lib/TouchPad/CLAUDE.md` (touch pad and its tuning tools). Read the matching one before changing that code, and read the TouchPad one before using or changing `tools/touch_*`.

`DEBUG_ESP_OOM` and the IRAM/2nd-heap MMU option are required build flags on ESP8266 when using `AsyncWebServer` — see the `#error`/`#warning` guards at the top of `Clocky.cpp` and the corresponding `build_flags` in `platformio.ini`.

## Hardware testing rules

- Clocky's piezo resonates around 1.9 kHz; keep alarm tunes within `BEEPER_MIN_HZ`–`BEEPER_MAX_HZ` (1350–3000 Hz, in `src/config.h`).

## Repository layout note

Keep the pin assignments in `src/config.h` consistent with the schematic in `hardware/`.
