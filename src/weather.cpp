#include "weather.h"
#include "clocky.h"  // webPrint()
#include <ArduinoJson.h>
#include <TimeLib.h>

#if defined(ESP32)
#include <WiFi.h>
#include <HTTPClient.h>
#else
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#endif

static const uint32_t REFRESH_MS = 30UL * 60UL * 1000UL;  // refetch interval while in weather mode
static const uint32_t RETRY_MS = 60UL * 1000UL;           // wait after a failed fetch
static const uint32_t STALE_MS = 2UL * 60UL * 60UL * 1000UL;  // older than this => fall back to the clock

WeatherForecast forecast = { "", 0, 0 };

static bool haveData = false;        // a forecast has been fetched for fetchDay
static uint32_t lastGoodMs = 0;      // millis() of that fetch
static int fetchDay = 0;             // day of the month it was for, so it expires at midnight
static uint32_t nextFetchMs = 0;     // millis() before which we won't try again
static bool fetchScheduled = false;  // false = fetch as soon as wanted
static int lastError = 0;            // last logged failure, so a repeating one logs once

// Looked up once per boot; the clock doesn't move while it's running.
static bool haveLocation = false;
static float siteLat = 0, siteLon = 0;

// One word (or two) for a WMO weather code, as used by Open-Meteo. The daily
// code is the most severe weather of the day, not the typical weather.
static const char *weatherText(int code) {
  if (code <= 1) return "Sunny";  // clear, mainly clear
  if (code == 2) return "Partly sunny";  // "Partly cloudy" is 3 px too wide for the OLED in 12pt
  if (code == 3) return "Cloudy";
  if (code <= 48) return "Foggy";
  if (code <= 57) return "Drizzle";
  if (code <= 67) return "Rainy";
  if (code <= 77) return "Snowy";
  if (code <= 82) return "Rainy";  // rain showers
  if (code <= 86) return "Snowy";  // snow showers
  return "Stormy";
}

// Blocking GET. Returns the HTTP status (negative = connection error); body
// is set only on 200.
static int httpGet(const String &url, String &body) {
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(4000);
  if (!http.begin(client, url)) return -1;
  const int code = http.GET();
  if (code == HTTP_CODE_OK) body = http.getString();
  http.end();
  return code;
}

// Logs a failure unless it's the same one as last time. Returns false.
static bool fail(const char *what, int code) {
  const int id = code * 2 + (what[0] == 'l');
  if (id != lastError) webPrint("Weather: %s failed (%d)\n", what, code);
  lastError = id;
  return false;
}

static const int BAD_REPLY = -100;  // got a 200, but not the JSON we expected

// Approximate location (usually the right city) from the public IP address,
// via ip-api.com: free for non-commercial use, no key.
static bool lookupLocation() {
  String body;
  const int code = httpGet(F("http://ip-api.com/json/?fields=status,lat,lon"), body);
  if (code != HTTP_CODE_OK) return fail("location lookup", code);

  StaticJsonDocument<192> doc;  // {"status":"success","lat":40.0,"lon":-100.0}
  if (deserializeJson(doc, body) || !doc["lat"].is<float>() || !doc["lon"].is<float>()) {
    return fail("location lookup", BAD_REPLY);
  }
  siteLat = doc["lat"];
  siteLon = doc["lon"];
  haveLocation = true;
  return true;
}

static bool fetchForecast() {
  if (!haveLocation && !lookupLocation()) return false;

  const String url = String(F("http://api.open-meteo.com/v1/forecast?latitude=")) + String(siteLat, 2) +
                     F("&longitude=") + String(siteLon, 2) +
                     F("&daily=weather_code,temperature_2m_max,temperature_2m_min"
                       "&temperature_unit=fahrenheit&forecast_days=1&timezone=auto");
  String body;
  const int code = httpGet(url, body);
  if (code != HTTP_CODE_OK) return fail("fetch", code);

  // Keep only {"daily":{"weather_code":[x],"temperature_2m_max":[x],"temperature_2m_min":[x]}}
  StaticJsonDocument<256> filter;
  filter["daily"]["weather_code"] = true;
  filter["daily"]["temperature_2m_max"] = true;
  filter["daily"]["temperature_2m_min"] = true;
  StaticJsonDocument<384> doc;
  if (deserializeJson(doc, body, DeserializationOption::Filter(filter))) return fail("fetch", BAD_REPLY);
  JsonVariant wmo = doc["daily"]["weather_code"][0];
  JsonVariant high = doc["daily"]["temperature_2m_max"][0];
  JsonVariant low = doc["daily"]["temperature_2m_min"][0];
  // A missing value arrives as null, which would otherwise read as 0.
  if (!wmo.is<int>() || !high.is<float>() || !low.is<float>()) return fail("fetch", BAD_REPLY);

  forecast.text = weatherText(wmo.as<int>());
  forecast.highF = lroundf(high.as<float>());
  forecast.lowF = lroundf(low.as<float>());
  haveData = true;
  lastGoodMs = millis();
  fetchDay = day();
  lastError = 0;
  webPrint("Weather: %s, high %d low %d\n", forecast.text, forecast.highF, forecast.lowF);
  return true;
}

bool weatherFresh() {
  return haveData && day() == fetchDay && (millis() - lastGoodMs) < STALE_MS;
}

void handleWeather(bool wanted) {
  if (!wanted || WiFi.status() != WL_CONNECTED) return;
  if (haveData && day() != fetchDay) {  // midnight has passed: get the new day's forecast now
    haveData = false;
    fetchScheduled = false;
  }
  // Signed difference so this stays correct across the 49-day millis() wrap.
  if (fetchScheduled && (int32_t)(millis() - nextFetchMs) < 0) return;

  const bool ok = fetchForecast();
  nextFetchMs = millis() + (ok ? REFRESH_MS : RETRY_MS);
  fetchScheduled = true;
}
