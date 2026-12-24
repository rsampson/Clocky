#pragma once

// Weather mode: today's forecast (one word plus high/low) from Open-Meteo,
// for the approximate location of this network's public IP address. Same
// services as the Sprinky project: free, no API key, plain HTTP. See
// weather.cpp for the details.

#include <Arduino.h>

struct WeatherForecast {
  const char *text;  // e.g. "Sunny", "Cloudy", "Rainy"
  int highF;         // today's maximum temperature, degrees F
  int lowF;          // today's minimum temperature, degrees F
};

extern WeatherForecast forecast;  // only meaningful while weatherFresh()

// Call every loop(). `wanted` = the clock is currently in weather mode;
// nothing is fetched while it's false or WiFi is down. A fetch blocks loop()
// (usually well under a second, several seconds if the network is bad).
void handleWeather(bool wanted);

// True when today's forecast was fetched recently enough to be worth showing.
// When false, the display falls back to the plain clock.
bool weatherFresh();
