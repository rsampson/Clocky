/**
 * When this program boots, it will load an SSID and password from nvmem.
 * If these credentials do not work for some reason, the ESP will create an Access
 * Point wifi with the SSID HOSTNAME (defined in config.h). You can then connect and use
 * the web dashboard's Setup tab to store credentials into the nvmem.
 *
 */
// Tested on ESP32 Wemos Lolin32  and ESP12-F (esp8266), make sure these match your board,
// otherwise strange results will occur.

#include "config.h"

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Fonts/FreeSans24pt7b.h>
#include <Fonts/FreeSans18pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Arduino.h>

// Declaration for an SSD1306 display connected to I2C (SDA, SCL pins)
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);   // SDA connects to D2, SCL  to D1 on the Wemos mini esp8266

// The capacitive touch pad (the clock's only button): see touch_input.h and
// lib/TouchPad.
#include "touch_input.h"

// Counts touches since boot. Only its value modulo NUM_MODES matters: each
// touch steps to the next mode, clock -> stocks -> weather -> sleep -> clock ...
// See currentMode() and updateOledDisplay().
unsigned int buttonPressCounter;
enum DisplayMode { MODE_CLOCK = 0, MODE_STOCKS = 1, MODE_WEATHER = 2, MODE_SLEEP = 3, NUM_MODES = 4 };
static inline int currentMode() { return buttonPressCounter % NUM_MODES; }

// Stock and weather fetches wait until the pad has been untouched this long: the TLS
// handshake has ~0.5 s stretches where even the touch Ticker can't run, long
// enough to swallow a whole tap, so don't start one while someone is tapping
// through the modes.
static const uint32_t FETCH_QUIET_MS = 3000;
// Entering stock or weather mode without fresh data shows a "Stocks..." or
// "Weather..." placeholder (so
// the touch visibly did something) for at most this long -- the quiet wait
// plus room for the fetch -- before falling back to the plain clock face.
static const uint32_t FETCH_PLACEHOLDER_MS = FETCH_QUIET_MS + 7000;
static uint32_t modeEnteredMs = 0;

#if defined(ESP32)
#include <WiFi.h>
#include <ESPmDNS.h>
#else

// esp8266
#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>
#include <umm_malloc/umm_heap_select.h>
#ifndef CORE_MOCK
#ifndef MMU_IRAM_HEAP
#warning Try MMU option '2nd heap shared' in 'tools' IDE menu (cf. https://arduino-esp8266.readthedocs.io/en/latest/mmu.html#option-summary)
#warning then check http://<ip>/heap
#endif  // MMU_IRAM_HEAP
#ifndef DEBUG_ESP_OOM
#error on ESP8266 with AsyncWebServer, you must define OOM debug option when developping
#endif
#endif
#endif

#include "wifi_manager.h"

#include <NTPClient.h>         // version 3.2.1 for ntp time client
#include <Timezone.h>          // https://github.com/JChristensen/Timezone
#include "time_manager.h"

#include <Preferences.h>
Preferences preferences;

#include <TimeLib.h>
#include <ElegantOTA.h>  // version 3.1.6 https://github.com/ayushsharma82/ElegantOTA

#include <CircularBuffer.hpp>         // version 1.4.0 https://github.com/rlogiacco/CircularBuffer
// Leftover from a temperature-averaging feature this project doesn't have
// (Clocky has no temp sensor) — declared and cleared but never filled/read.
// Kept only because CLAUDE.md/other tooling may reference it; safe to delete.
CircularBuffer<float, 24> dayBuffer;

#include "web_server.h"
#include "clocky.h"
#include "stocks.h"
#include "weather.h"

#include <Ticker.h>

#if !defined(ESP32)
#include <core_esp8266_waveform.h>  // startWaveformClockCycles(), stopWaveform()
#endif

// --- Piezo beeper: differential drive ---
// The piezo sits between BUZZER_PIN (D6) and BUZZER_PIN_N (D5), and D5 always
// carries the complement of D6, so the piezo sees +/-3.3 V (6.6 V peak to
// peak) instead of 0..3.3 V: about 6 dB louder, with no extra parts. A piezo
// still wired from D6 to GND works exactly as before (D5 just toggles unused).
// The core's waveform generator does this: D5 is started locked to D6 half a
// period later. That needs its phase-locked mode (enablePhaseLockedWaveform()
// in setup()); the default PWM-locked generator ignores phase alignment and
// would leave the two pins at an arbitrary, possibly cancelling, phase.
// ESP32 builds keep plain single-ended tone() on BUZZER_PIN.
static void buzzerOff() {
  noTone(BUZZER_PIN);
#if !defined(ESP32)
  noTone(BUZZER_PIN_N);
#endif
}

static void buzzerTone(unsigned int freq, unsigned long ms) {
#if defined(ESP32)
  tone(BUZZER_PIN, freq, ms);
#else
  if (freq == 0) {
    buzzerOff();
    return;
  }
  const uint32_t period = microsecondsToClockCycles(1000000UL) / freq;
  const uint32_t high = period / 2;
  const uint32_t low = period - high;
  uint32_t run = microsecondsToClockCycles(ms * 1000UL);  // rounded up to whole periods, as tone() does
  run += period - 1;
  run -= run % period;
  stopWaveform(BUZZER_PIN_N);  // only a freshly started waveform is phase-aligned
  startWaveformClockCycles(BUZZER_PIN, high, low, run);                        // changes on the fly if already running
  startWaveformClockCycles(BUZZER_PIN_N, high, low, run, BUZZER_PIN, high);   // rises as D6 falls
#endif
}

//Function Prototypes
void runAlarm(void);

// String forms of runHour/runMinute, kept around so they can be handed straight
// to Preferences.putString()/getString() without re-formatting each time.
String stored_hour, stored_minute;

// Input values
uint16_t runHour = 2;     // hour to start running
uint16_t runMinute = 10;  // minute to start running

bool disable;                // true = settable alarm is muted (hourly chime is unaffected)
uint8_t activeDays = 0x7F;   // which weekdays the alarm fires on; see clocky.h for the bit layout
char charBuf[bufferSize];    // holds the drained debug log text; see debug.cpp
String bootTime;

void setup() {

  Serial.begin(115200);

#if !defined(ESP32)
  enablePhaseLockedWaveform();  // needed for the complementary buzzer drive; see buzzerTone()
  pinMode(BUZZER_PIN_N, OUTPUT);
  digitalWrite(BUZZER_PIN_N, LOW);
#endif
  pinMode(BUZZER_PIN, OUTPUT);
  touchInputBegin();  // also learns the untouched baseline, so keep hands off at boot
  pinMode(ledPin, OUTPUT);

  buzzerTone(highTone, 1000);  // audible boot beep

  // Preferences is the NVS-backed key/value store (not EEPROM.h) used for every
  // setting the web UI can change: Wi-Fi credentials, time zone, alarm schedule.
  if (!preferences.begin("Settings")) {
    Serial.println(F("Failed to open preferences."));
    ESP.restart();
  }

  tz = TZstringToPointer(preferences.getString("tz", "UTC"));
  printTZ(tz);

  // Kick off the non-blocking WiFi state machine; handleWiFi() in loop()
  // drives the connection (including the very first attempt) from here.
  currentWifiState = WIFI_STATE_DISCONNECTED;

  // NTPClient just opens a local UDP socket here; it hasn't talked to a time
  // server yet (WiFi isn't connected at this point in setup()). setSyncProvider
  // tells TimeLib to call getNtpTime() whenever it needs a fresh time, and
  // getNtpTime() reads whatever NTPClient last fetched (or 0 if nothing yet).
  // The very first call below will get 0, so TimeLib just marks itself
  // "needs sync" rather than adopting a bogus time. See the initialTimeSynced
  // block in loop() for how we force a real resync once WiFi actually connects.
  timeClient.begin();
  setSyncProvider(getNtpTime);
  setSyncInterval(300);  // re-run getNtpTime() at most every 5 minutes

  dayBuffer.clear();

  // Load saved alarm settings; defaults here match a fresh/never-configured device.
  runHour = (stored_hour = preferences.getString("hour", "8")).toInt();
  runMinute = (stored_minute = preferences.getString("minute", "0")).toInt();
  disable = preferences.getBool("disable", false);  // missing key => alarm enabled
  activeDays = preferences.getUChar("activeDays", 0x7F);  // 0x7F = every day

  Serial.println(F("configuring web server"));
  setUpWebServer();  // starts the AsyncWebServer; see web_server.cpp for routes

  touchInputAddRoutes(server);  // TOUCH_DIAG builds only
  ElegantOTA.begin(&server);  // adds the /update page to the same web server
  // (No "up at ..." boot message here — the clock hasn't synced yet, so it would
  // just log 00:00:00. The "WiFi up: <ip>" line from wifi_manager.cpp marks the
  // boot in the web log instead.)
  // getBootReasonMessage(bootReasonMessage, BOOT_REASON_MESSAGE_SIZE);
  // webPrint("Reset reason: %s\n", bootReasonMessage);

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {  // Address 0x3D for 128x64
    Serial.println(F("SSD1306 allocation failed"));
    for (;;)
      ;
  }

  display.clearDisplay();

  display.setTextSize(1);               // Normal 1:1 pixel scale
  display.setTextColor(SSD1306_WHITE);  // Draw white text
  display.setFont(&FreeSans12pt7b);
  display.setCursor(0,20);               // Start at top-left corner
  display.println("booting");
  display.display();
  // Note: setup() does NOT wait for a touch or for WiFi/NTP here — loop() starts
  // immediately so the clock can sync as soon as possible after a power cycle.

  Serial.println(F("We Are Go!"));
}

// Sets up font/cursor and fills buf with what the desk clock shows right now.
// Cycles based on the current second, so day-of-week and date each get one
// 1-second slot per 5 seconds, while the time itself (the thing you actually
// glance at) gets 3 of the 5 slots. Shared by clock mode and by stock and
// weather modes' fallback when they have no fresh data.
static void prepClockFace(char *buf) {
  int hr = hour() % 12;
  if (hr == 0) hr = 12;  // convert 24h hour() to 12h display, with 0 shown as 12

  switch (second() % 5) {
    case 0:  // day of week, e.g. "Mon"
      display.setFont(&FreeSans18pt7b);
      display.setCursor(0, 28);
      sprintf(buf, "   %s", dayShortStr(weekday()));
      break;
    case 1:  // display time 3 times longer than day of week or date
    case 2:
    case 3:
      display.setFont(&FreeSans24pt7b);
      display.setCursor(3, 31);
      sprintf(buf, "%2d:%02d", hr, minute());
      break;
    case 4:  // month + day, e.g. "Aug 22"
      display.setFont(&FreeSans12pt7b);
      display.setCursor(12, 25);
      sprintf(buf, " %s %2d", monthShortStr(month()), day());
      break;
  }
}

// Stock mode's face: each index gets 3 seconds, showing its value and a
// one-letter name together (e.g. "34567 D", "5123 S", "23456 N") so there's no
// separate name screen to wait through. The three indexes rotate every 9
// seconds. Values are rounded to whole points, with a small up/down triangle
// at the right showing direction versus the previous close.
static void prepStockFace(char *buf) {
  unsigned int slot = now() % (NUM_STOCKS * 3);
  const StockIndex &s = stocks[slot / 3];

  // Draws the whole face itself: value in 12pt, one-letter name in 9pt.
  char value[12];
  sprintf(value, "%ld", lroundf(s.price));
  char tag[2] = { s.label[0], 0 };

  // Centre value + gap + letter in the space left of the triangle.
  const int arrowW = 12, gap = 5;
  int avail = SCREEN_WIDTH - arrowW - 2;
  int16_t x1, y1, tx1, ty1;
  uint16_t w, h, tw, th;
  display.setFont(&FreeSans12pt7b);
  display.getTextBounds(value, 0, 25, &x1, &y1, &w, &h);
  display.setFont(&FreeSans9pt7b);
  display.getTextBounds(tag, 0, 25, &tx1, &ty1, &tw, &th);
  int x = (avail - ((int)w + gap + (int)tw)) / 2 - x1;
  if (x < 0) x = 0;
  display.setCursor(x + (int)w + gap, 25);
  display.print(tag);
  display.setFont(&FreeSans12pt7b);
  display.setCursor(x, 25);
  display.print(value);
  buf[0] = '\0';  // nothing left for updateOledDisplay() to print

  if (s.price != s.prevClose) {
    int ax = SCREEN_WIDTH - arrowW;  // left edge of the triangle
    if (s.price > s.prevClose) {
      display.fillTriangle(ax, 22, ax + arrowW - 1, 22, ax + arrowW / 2, 10, SSD1306_WHITE);  // up
    } else {
      display.fillTriangle(ax, 10, ax + arrowW - 1, 10, ax + arrowW / 2, 22, SSD1306_WHITE);  // down
    }
  }
}

// Prints text horizontally centred with its baseline at y, in the current font.
static void printCentred(const char *text, int y) {
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds(text, 0, y, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - (int)w) / 2 - x1, y);
  display.print(text);
}

// Prints text centred on the screen, both ways, in the largest font it fits.
static void printLargest(const char *text) {
  static const GFXfont *const fonts[] = { &FreeSans18pt7b, &FreeSans12pt7b, &FreeSans9pt7b };
  int16_t x1, y1;
  uint16_t w, h;
  display.setTextWrap(false);  // or getTextBounds() would wrap, and never report text as too wide
  for (const GFXfont *font : fonts) {
    display.setFont(font);
    display.getTextBounds(text, 0, 0, &x1, &y1, &w, &h);
    if (w <= SCREEN_WIDTH) break;
  }
  printCentred(text, (SCREEN_HEIGHT - (int)h) / 2 - y1);
  display.setTextWrap(true);
}

// Weather mode's face: alternates every 3 seconds between today's forecast
// ("Sunny") and today's high / low in degrees F ("72 / 55"), like the stock
// indexes in stock mode. Draws everything itself.
static void prepWeatherFace(char *buf) {
  if (now() % 6 < 3) {
    printLargest(forecast.text);
  } else {
    char temps[24];
    snprintf(temps, sizeof(temps), "%d / %d", forecast.highF, forecast.lowF);
    printLargest(temps);
  }
  buf[0] = '\0';  // nothing left for updateOledDisplay() to print
}

// Called twice a second from loop(). Which of the four display modes is
// shown depends only on buttonPressCounter (bumped once per touch) modulo
// NUM_MODES — there's no separate "mode" variable. See currentMode().
void updateOledDisplay(void) {

  char buf[20];

  display.clearDisplay();

  // AP-mode provisioning screen: when WiFi credentials haven't worked and
  // Clocky has fallen back to being its own access point, the clock is
  // meaningless (no NTP sync) — instead show the SoftAP IP the user needs to
  // type into a browser to reach the Setup tab. The AP address is the fixed
  // 192.168.4.1 configured in wifi_manager.cpp's setUpAP().
  if (currentWifiState == WIFI_STATE_AP_MODE) {
    display.setFont(&FreeSans12pt7b);
    printCentred(WiFi.softAPIP().toString().c_str(), 25);
    display.display();
    return;
  }

  sprintf(buf, " ");
  //display.setTextColor(SSD1306_WHITE);
  //display.invertDisplay(true);

  switch (currentMode()) {
    case MODE_CLOCK:               // desk-clock mode (the default at boot)
    case MODE_STOCKS:              // stock-index mode: Dow / S&P 500 / Nasdaq
    case MODE_WEATHER:             // weather mode: today's forecast, high and low
      digitalWrite(ledPin, LOW);  // turn on the night lite
      // Stock or weather mode without fresh data: right after entering it (while the
      // first fetch is pending) show a placeholder, so the mode change is
      // visible at once; after that (WiFi down, fetch failed, data gone
      // stale) it behaves exactly like the desk clock until handleStocks()
      // or handleWeather() in loop() gets good values.
      if (currentMode() == MODE_STOCKS && stocksFresh()) {
        prepStockFace(buf);
      } else if (currentMode() == MODE_WEATHER && weatherFresh()) {
        prepWeatherFace(buf);
      } else if (currentMode() != MODE_CLOCK && currentWifiState == WIFI_STATE_CONNECTED &&
                 millis() - modeEnteredMs < FETCH_PLACEHOLDER_MS) {
        display.setFont(&FreeSans12pt7b);
        printCentred(currentMode() == MODE_STOCKS ? "Stocks..." : "Weather...", 25);
        buf[0] = '\0';
      } else {
        prepClockFace(buf);
      }
      break;
    case MODE_SLEEP:  // sleep mode: screen mostly dark
      digitalWrite(ledPin, HIGH) ;  // turn off the night lite
      // NOTE: deliberately no noTone() here. Sleep mode only suppresses the
      // display light; the settable alarm must keep sounding to wake the user
      // (it's silenced by a touch, which steps on to desk-clock mode). The
      // hourly chime is already prevented from ringing in sleep mode by the
      // currentMode() != MODE_SLEEP guard in runAlarm().
      // A "breathing" dot in the centre as an "I'm still alive" indicator: blank,
      // single pixel, 2x2 square, single pixel, one second each.
      switch (second() % 4) {
        case 1:
        case 3:
          display.drawPixel(SCREEN_WIDTH / 2, SCREEN_HEIGHT / 2, SSD1306_WHITE);
          break;
        case 2:
          display.fillRect(SCREEN_WIDTH / 2 - 1, SCREEN_HEIGHT / 2 - 1, 2, 2, SSD1306_WHITE);
          break;
      }
      buf[0] = '\0';  // nothing left to print
      break;
  }
  display.print(buf);
  display.display();
}

// --- Alarm tune ---
// The settable alarm plays this little tune on a loop until a touch silences
// it. Notes are stepped by a Ticker (a hardware-timer callback) rather than
// from loop(), because loop() stalls for seconds at a time (hourly chime, stock fetch) — far too
// uneven to keep a rhythm. freq 0 = a rest.
struct Note {
  uint16_t freq;  // Hz
  uint8_t beats;  // how many ALARM_BEAT_MS until the next note starts
};

// Note frequencies (equal temperament; S = sharp). All must lie within
// BEEPER_MIN_HZ..BEEPER_MAX_HZ in config.h. The ditty and hornpipe are wider
// than an octave, so each is transposed to the key that needs the fewest octave
// jumps, then any note still outside G6..G7 is moved by an octave.
// ALARM_TUNE (config.h) picks the tune.
enum : uint16_t {
  N_F6 = 1397, N_G6 = 1568, N_GS6 = 1661, N_A6 = 1760, N_AS6 = 1865, N_B6 = 1976, N_C7 = 2093,
  N_CS7 = 2217, N_D7 = 2349, N_DS7 = 2489, N_E7 = 2637, N_F7 = 2794, N_FS7 = 2960
};

#if ALARM_TUNE == 2
// "Reveille" (US bugle call) in B-flat, which puts its home note (1865 Hz) by
// the piezo's resonance. One table row per 2/4 bar; a beat is a sixteenth note.
static const uint16_t ALARM_BEAT_MS = 125;
static constexpr Note alarmTune[] = {
  { N_F6, 2 },  // pickup
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_D7, 2 },  // 1
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_D7, 2 },  // 2
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_AS6, 2 },  // 3
  { N_D7, 4 }, { N_AS6, 2 }, { N_F6, 2 },  // 4
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_D7, 2 },  // 5
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_D7, 2 },  // 6
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_F6, 2 },  // 7
  { N_AS6, 6 }, { N_D7, 2 },  // 8
  { N_D7, 2 }, { N_D7, 2 }, { N_D7, 2 }, { N_D7, 2 },  // 9
  { N_F7, 4 }, { N_D7, 2 }, { N_AS6, 2 },  // 10
  { N_D7, 2 }, { N_AS6, 2 }, { N_D7, 2 }, { N_AS6, 2 },  // 11
  { N_D7, 4 }, { N_AS6, 2 }, { N_D7, 2 },  // 12
  { N_D7, 2 }, { N_D7, 2 }, { N_D7, 2 }, { N_D7, 2 },  // 13
  { N_F7, 4 }, { N_D7, 2 }, { N_AS6, 2 },  // 14
  { N_D7, 2 }, { N_AS6, 2 }, { N_F6, 2 }, { N_F6, 2 },  // 15
  { N_AS6, 6 }, { N_F6, 2 },  // 16
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_D7, 2 },  // 17
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_D7, 2 },  // 18
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_AS6, 2 },  // 19
  { N_D7, 4 }, { N_AS6, 2 }, { N_F6, 2 },  // 20
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_D7, 2 },  // 21
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_D7, 2 },  // 22
  { N_AS6, 2 }, { N_D7, 1 }, { N_AS6, 1 }, { N_F6, 2 }, { N_F6, 2 },  // 23
  { N_AS6, 6 }, { 0, 8 },  // 24
};
#elif ALARM_TUNE == 1
// The Sailor's Hornpipe, transposed from G up to C# (the key that needs the
// fewest octave jumps: 16 of 107 intervals change). One table row per bar; a
// beat is an eighth note. Both 8-bar parts are played once each
// (no repeats), then a short rest before the whole thing loops.
static const uint16_t ALARM_BEAT_MS = 140;
static constexpr Note alarmTune[] = {
  // --- first part ---
  { N_CS7, 1 }, { N_C7, 1 },
  { N_CS7, 2 }, { N_CS7, 2 }, { N_CS7, 2 }, { N_GS6, 1 }, { N_FS7, 1 },
  { N_F7, 1 }, { N_GS6, 1 }, { N_CS7, 1 }, { N_C7, 1 }, { N_CS7, 1 }, { N_F7, 1 }, { N_DS7, 1 }, { N_CS7, 1 },
  { N_DS7, 2 }, { N_DS7, 2 }, { N_DS7, 2 }, { N_DS7, 1 }, { N_CS7, 1 },
  { N_C7, 1 }, { N_DS7, 1 }, { N_GS6, 2 }, { N_GS6, 2 }, { N_AS6, 1 }, { N_C7, 1 },
  { N_CS7, 1 }, { N_C7, 1 }, { N_AS6, 1 }, { N_GS6, 1 }, { N_AS6, 1 }, { N_GS6, 1 }, { N_FS7, 1 }, { N_F7, 1 },
  { N_FS7, 1 }, { N_F7, 1 }, { N_DS7, 1 }, { N_CS7, 1 }, { N_CS7, 1 }, { N_C7, 1 }, { N_AS6, 1 }, { N_GS6, 1 },
  { N_AS6, 1 }, { N_CS7, 1 }, { N_C7, 1 }, { N_DS7, 1 }, { N_CS7, 1 }, { N_F7, 1 }, { N_DS7, 1 }, { N_FS7, 1 },
  { N_F7, 2 }, { N_CS7, 2 }, { N_CS7, 2 },
  // --- second part ---
  { N_GS6, 1 }, { N_FS7, 1 },
  { N_F7, 1 }, { N_GS6, 1 }, { N_CS7, 1 }, { N_GS6, 1 }, { N_F7, 1 }, { N_GS6, 1 }, { N_CS7, 1 }, { N_GS6, 1 },
  { N_AS6, 2 }, { N_FS7, 2 }, { N_FS7, 2 }, { N_AS6, 1 }, { N_GS6, 1 },
  { N_G6, 1 }, { N_AS6, 1 }, { N_DS7, 1 }, { N_AS6, 1 }, { N_G6, 1 }, { N_AS6, 1 }, { N_DS7, 1 }, { N_AS6, 1 },
  { N_C7, 2 }, { N_GS6, 2 }, { N_GS6, 2 }, { N_DS7, 1 }, { N_F7, 1 },
  { N_FS7, 1 }, { N_F7, 1 }, { N_FS7, 1 }, { N_GS6, 1 }, { N_AS6, 1 }, { N_GS6, 1 }, { N_FS7, 1 }, { N_F7, 1 },
  { N_FS7, 1 }, { N_F7, 1 }, { N_DS7, 1 }, { N_CS7, 1 }, { N_CS7, 1 }, { N_C7, 1 }, { N_AS6, 1 }, { N_GS6, 1 },
  { N_AS6, 1 }, { N_CS7, 1 }, { N_C7, 1 }, { N_DS7, 1 }, { N_CS7, 1 }, { N_F7, 1 }, { N_DS7, 1 }, { N_FS7, 1 },
  { N_F7, 2 }, { N_CS7, 2 }, { N_CS7, 2 },
  { 0, 6 },
};
#elif ALARM_TUNE == 0
// The original ditty, transposed from G to A: four short phrases, then a pause.
static const uint16_t ALARM_BEAT_MS = 170;
static constexpr Note alarmTune[] = {
  { N_E7, 1 }, { N_A6, 1 }, { N_CS7, 1 }, { N_E7, 2 }, { N_CS7, 1 }, { N_E7, 3 }, { 0, 1 },
  { N_FS7, 1 }, { N_E7, 1 }, { N_CS7, 1 }, { N_A6, 2 }, { N_B6, 1 }, { N_CS7, 3 }, { 0, 1 },
  { N_E7, 1 }, { N_A6, 1 }, { N_CS7, 1 }, { N_E7, 2 }, { N_CS7, 1 }, { N_FS7, 3 }, { 0, 1 },
  { N_E7, 1 }, { N_CS7, 1 }, { N_B6, 1 }, { N_A6, 2 }, { N_GS6, 1 }, { N_A6, 3 }, { 0, 5 },
};
#else
#error "ALARM_TUNE must be 0, 1 or 2 (see config.h)"
#endif
static const uint8_t ALARM_TUNE_LEN = sizeof(alarmTune) / sizeof(alarmTune[0]);

// Every sound must sit in the piezo's usable octave (see config.h).
constexpr bool inBeeperRange(unsigned hz) { return hz >= BEEPER_MIN_HZ && hz <= BEEPER_MAX_HZ; }
constexpr bool tuneInBeeperRange() {
  for (const Note &n : alarmTune)
    if (n.freq != 0 && !inBeeperRange(n.freq)) return false;
  return true;
}
static_assert(tuneInBeeperRange(), "alarm tune note outside BEEPER_MIN_HZ..BEEPER_MAX_HZ");
static_assert(inBeeperRange(highTone) && inBeeperRange(lowTone) && inBeeperRange(touchBlipHz),
              "chime/blip tone outside BEEPER_MIN_HZ..BEEPER_MAX_HZ");

static Ticker alarmTicker;
static volatile bool alarmRinging = false;  // true from the alarm firing until a touch
static uint8_t alarmNoteIdx = 0;

// Ticker callback: sound the current note and schedule the next one.
static void playNextAlarmNote() {
  if (!alarmRinging) return;
  const Note &n = alarmTune[alarmNoteIdx];
  alarmNoteIdx = (alarmNoteIdx + 1) % ALARM_TUNE_LEN;
  uint32_t ms = (uint32_t)n.beats * ALARM_BEAT_MS;
  if (n.freq) {
    buzzerTone(n.freq, ms - 25);  // stop a touch early so repeated notes stay distinct
  } else {
    buzzerOff();
  }
  alarmTicker.once_ms(ms, playNextAlarmNote);
}

static void startAlarmTune() {
  alarmNoteIdx = 0;
  alarmRinging = true;
  playNextAlarmNote();
}

static void stopAlarmTune() {
  alarmRinging = false;
  alarmTicker.detach();
  buzzerOff();
}

// Called every loop() iteration. Handles two independent things: the hourly
// chime (always active unless in sleep mode) and the settable alarm (gated by
// disable/activeDays). Both compare against the same `now()` snapshot so they
// can't disagree about what time it currently is mid-function.
void runAlarm() {

  time_t t = now();  // Store the current time atomically

  int hr = hour(t) % 12;
  if (hr == 0) hr = 12;

  // Hourly chime: rings once per hour of the 12-hour clock (e.g. 7 chimes at
  // 7:00), muted only by sleep mode — NOT by the `disable`/alarm settings below —
  // and skipped while the alarm tune is playing, so the two don't talk over each other.
  // This whole block is blocking (delay() calls totalling ~1s per chime), so at
  // 12 o'clock it can tie up loop() for several seconds.
  if (minute(t) == 0 && second(t) == 0 && currentMode() != MODE_SLEEP && !alarmRinging) {
    for (int i = 0; i < hr; i++) {
      buzzerTone(highTone, 150);  // C#7
      delay(300);
      buzzerTone(lowTone, 250);   // B6
      delay(700);
      buzzerOff();
    }
    delay(400);  // prevent reentrance: keeps this from re-triggering within the same second
  }

  if (disable) {  // bail out if alarm is disabled
    return;
  }
  // weekday(t) is 1=Sunday..7=Saturday; activeDays bit 0=Sunday..bit 6=Saturday.
  if (!(activeDays & (1 << (weekday(t) - 1)))) {  // bail out if today isn't an alarm day
    return;
  }
  // process alarm: fires once when the clock reaches the configured hour/minute.
  // runAlarm() runs every loop() iteration, so second() == 0 stays true for many
  // iterations — latch on the triggering minute so we only log/beep once, not
  // once per loop through that whole second.
  static int lastFiredMinuteOfDay = -1;
  int minuteOfDay = hour(t) * 60 + minute(t);
  if (minuteOfDay == runHour * 60 + runMinute && minuteOfDay != lastFiredMinuteOfDay) {
    lastFiredMinuteOfDay = minuteOfDay;
    webPrint("Alarm run at: %d hour and %d minutes\n", runHour, runMinute);
    startAlarmTune();  // loops until a touch calls stopAlarmTune()
  }
}



long unsigned previousTime = 0;
bool initialTimeSynced = false;

void loop() {

  handleWiFi();         // non-blocking wifi connect/reconnect state machine
  // Only poll NTP when actually connected: NTPClient::update() blocks ~1s on a
  // UDP receive timeout when there's no link, which would stall loop() (touch
  // sampling, the alarm check) for the whole duration of a WiFi outage.
  // TimeLib's now() keeps free-running off millis() in the meantime.
  if (WiFi.status() == WL_CONNECTED) {
    timeClient.update();  // run ntp time client
  }
  runAlarm();           // activate alarm if correct time
  ElegantOTA.loop();    // services any in-progress /update firmware upload

  // Deferred reboot: /api/reboot sets rebootAt instead of calling ESP.restart()
  // inline, so the HTTP response has time to flush to the browser first.
  if (rebootAt != 0 && millis() >= rebootAt) {
    ESP.restart();
  }

  // setup() calls setSyncProvider() before WiFi exists, so that first sync
  // fails and TimeLib won't retry on its own for a full syncInterval. Force
  // one resync as soon as we have a connection so the clock is right at boot.
  if (!initialTimeSynced && currentWifiState == WIFI_STATE_CONNECTED) {
    initialTimeSynced = true;
    setTime(getNtpTime());
  }

  // Each touch steps to the next display mode and silences a ringing alarm.
  while (touchInputTakePress()) {
    buttonPressCounter++;        // steps to the next mode (clock/stocks/weather/sleep); see updateOledDisplay()
    modeEnteredMs = millis();
    stopAlarmTune();             // a touch silences an in-progress alarm
    buzzerTone(touchBlipHz, 7);  // short beep to confirm the touch registered
    previousTime = 0;            // redraw right away, before any (blocking) fetch below
    touchInputLogPress();        // after the beep, so logging can't delay the feedback
  }
  touchInputLogHealth();

  if (millis() > previousTime + 500) {  // update display twice per second
    previousTime = millis();
    updateOledDisplay();  // update the physical OLED display
  }

  // Stock mode only: fetch/refresh the index values. Blocks for a few seconds
  // per fetch (TLS handshake), so it runs after the display update above and
  // only while the mode is actually selected, and only once the pad has been
  // untouched for FETCH_QUIET_MS (see there). Weather mode likewise.
  const bool padQuiet = touchInputMsSinceLastPress() >= FETCH_QUIET_MS;
  handleStocks(currentMode() == MODE_STOCKS && padQuiet);
  handleWeather(currentMode() == MODE_WEATHER && padQuiet);
#if !defined(ESP32)
  //We don't need to call this explicitly on ESP32 but we do on 8266
  MDNS.update();
#endif
}
