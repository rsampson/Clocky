# Clocky

A simple desk clock for the ESP8266 / ESP32 with a web interface for configuration.

<img src="src/images/enclosure-render.png" alt="3D rendering of the printable Clocky enclosure, showing the screen window, beeper grill, and the touch end of the circuit board at the front" width="480">

*3D rendering of the printable enclosure. The STL and 3MF files are in [`hardware/`](hardware/).*

## Features

- Synchronizes time over NTP and automatically corrects for daylight saving time.
- Web interface for setting the time zone, alarm, and Wi-Fi credentials.
- Displays day of week, date, month, and 12-hour time.
- Hourly chime and settable alarm via a piezo beeper. The alarm plays "Reveille" on a loop until the touch pad is touched ("The Sailor's Hornpipe" or a short ditty can be selected at compile time with `ALARM_TUNE` in [`src/config.h`](src/config.h)). Alarms have per-day scheduling (e.g. weekdays only) and a "next alarm" readout on the dashboard.
- Four display modes, stepped through with a touch pad: desk clock → stock indexes → weather → sleep → desk clock. A short beep confirms each touch.
- Stock-index mode that shows the current Dow, S&P 500, and Nasdaq Composite values (fetched from Yahoo Finance every 5 minutes while the mode is selected), each with an up/down marker versus the previous close. If the values can't be fetched (no Wi-Fi, no internet, the data source is down), this mode simply shows the normal clock until they can.
- Weather mode that shows today's forecast ("Sunny", "Cloudy", "Rainy", ...) with the high and low temperature in °F, from [Open-Meteo](https://open-meteo.com/) (no account or key needed). It is fetched on entering the mode and every 30 minutes while the mode is selected. The location is looked up from your public IP address with [ip-api.com](https://ip-api.com/), so it is approximate, and a VPN can throw it off. The word describes the most severe weather expected that day, so a brief shower can make it "Rainy". Like stock mode, it shows the normal clock if the forecast can't be fetched.
- Sleep mode that suppresses the display light and the hourly chime. The settable alarm still sounds in sleep mode (that's the point of an alarm) and is silenced with a touch. A small "breathing" dot in the centre of the screen shows the clock is still running.
- OTA (over-the-air) firmware updates via the web interface.

> [!CAUTION]
> This is a hobby project with no guarantees of reliability. Wi-Fi drops, NTP failures, power outages, and plain old bugs can all cause the alarm to not go off. Don't rely on it for anything you can't afford to be late for — the author is not responsible if it fails and you oversleep.

## Hardware Required

- ESP8266 (e.g. ESP12-F) or ESP32 (e.g. Wemos Lolin32)
- SSD1306 OLED display (128x32)
- Piezo beeper (optional — omit if no chime or alarm is needed)
- A touch pad made from any conductive material (required — see below)

### Wiring

| Component        | Pin |
|-------------------|-----|
| Piezo beeper       | D6 and D5 (piezo connected between them, not to GND) |
| Touch pad sensor   | D7  |
| Touch pad driver   | D3 (through a 300k resistor) |
| Status LED         | D4  |

The touch pad is the only input for switching the clock between desk clock, stock-index, weather, and sleep modes, so it is not optional. It works by wiring the conductor directly to input pin D7, and also to output pin D3 through a 300k resistor. Touching the pad adds body capacitance to the circuit, which slows the signal from the driver pin to the sensor pin — this delay is what the firmware detects to register a touch.

The piezo is driven differentially on ESP8266: D5 always carries the inverse of D6, so connecting the piezo between D6 and D5 gives it twice the voltage swing (6.6 V peak to peak instead of 3.3 V), which makes it noticeably louder with no extra parts. A piezo wired from D6 to GND still works, just at the original volume. (ESP32 builds drive D6 only.)

Pin assignments and other hardware constants can be changed in [`src/config.h`](src/config.h).

## Building and Flashing

This is a [PlatformIO](https://platformio.org/) project (see [`platformio.ini`](platformio.ini) for the board configuration and library dependencies).

```bash
pio run                       # build
pio run -t upload             # build and flash over serial
pio device monitor            # serial monitor (115200 baud)
```

## Getting Started

1. Flash the firmware as above.
2. On first boot there are no Wi-Fi settings, so after about 45 seconds the clock starts its own open access point, `clocky`, and shows `192.168.4.1` on its screen. Connect to it and open that address in a browser.
3. On the Setup tab, enter your Wi-Fi router's SSID and password to join the clock to your LAN. Enter both every time you save: the fields don't keep the old values, and a blank password is saved as blank (a blank SSID is rejected).
4. Once connected, the clock is reachable at `clocky.local` (mDNS) or the IP assigned by your router.
5. Use the web interface to set the time zone, configure the alarm, and perform OTA firmware updates (no serial connection needed after this point).

### Web Dashboard

| Status | Alarm | Setup |
|---|---|---|
| ![Status tab showing an analog clock face, next alarm, WiFi signal, and a debug log](src/images/status_page.png) | ![Alarm tab showing the alarm on/off switch, alarm time, and day-of-week selection](src/images/alarm_page.png) | ![Setup tab showing WiFi credentials, time zone selection, and maintenance actions](src/images/setup_page.png) |

## Project Structure

```
platformio.ini    Board configuration and library dependencies
src/
  config.h          Hardware constants: pins, display size, tones, alarm tune
  Clocky.cpp        Entry point (setup/loop), display, chime and alarm
  wifi_manager.*    Wi-Fi connection state machine / AP fallback
  time_manager.*    NTP sync and time zone handling
  touch_input.*     Touch pad sampling and press handling
  stocks.*          Stock-index data
  weather.*         Weather forecast data
  web_server.*      AsyncWebServer instance, routes, and JSON REST API
  web_assets.*      Embedded HTML/CSS/JS for the web dashboard
  debug.cpp         Debug log telemetry
lib/TouchPad/       Reusable touch pad library
tools/              Dashboard mock server and touch pad tuning tools
hardware/           KiCad PCB, fabrication files, and printable enclosure
```

## Notes

- [`platformio.ini`](platformio.ini) only defines ESP8266 environments. The source has ESP32 branches, but building for ESP32 means adding an environment yourself.
- The default hostname is `clocky`; this can be changed in [`src/config.h`](src/config.h).

## License

[MIT](src/LICENSE)
