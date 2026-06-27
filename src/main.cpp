// Final Dash ESP32 — by Louie.
// Board: ESP32-2432S0248R-PLUS / ST7789 240x320 / XPT2046 touch.
//
// UI is built with LVGL: a horizontal tileview gives smooth follow-finger swipe
// between platforms, a counter animation rolls the follower number up/down, the
// default theme provides dark/light modes, and lv_keyboard/lv_list handle Wi-Fi
// and account setup. The network + storage layer is kept from the original.

#ifdef NATIVE_SIM
#include "native_compat.h"
#else
#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <esp_sntp.h>
#endif
#include <ArduinoJson.h>
#include <lvgl.h>
#include <sys/time.h>
#include <time.h>
#include <vector>

// ---------------------------------------------------------------------------
// Hardware / config
// ---------------------------------------------------------------------------
namespace {
constexpr int kScreenW = 320;
constexpr int kScreenH = 240;

constexpr int kBacklightPin = 21;

// Back-side RGB LED, verified on this exact board revision (the manual's color
// labels do not match the installed board). All three channels are active-low.
constexpr int kLedRedPin = 22;
constexpr int kLedGreenPin = 17;
constexpr int kLedBluePin = 16;
constexpr uint32_t kBootLedMs = 5000;
constexpr uint32_t kWifiLedStepMs = 250;
constexpr uint32_t kPomoAlertStepMs = 350;

constexpr int kTouchIrq = 36;
constexpr int kTouchMiso = 39;
constexpr int kTouchMosi = 32;
constexpr int kTouchCs = 33;
constexpr int kTouchClk = 25;
constexpr int kTouchMinX = 520;
constexpr int kTouchMaxX = 3650;
constexpr int kTouchMinY = 300;
constexpr int kTouchMaxY = 3660;

constexpr int kMaxWifi = 10;
constexpr uint32_t kDefaultRefreshMs = 30UL * 1000UL;  // 30 seconds
constexpr uint32_t kDefaultRotateMs = 10UL * 1000UL;   // 10 seconds per platform
constexpr uint32_t kDefaultStockMs = 15UL * 1000UL;    // 15 seconds for stocks
constexpr uint32_t kMinRefreshMs = 5UL * 1000UL;       // refresh interval floor
constexpr uint32_t kDefaultNtpSyncMs = 60UL * 60UL * 1000UL;  // 60 min, like a desktop OS
constexpr uint32_t kMinNtpSyncMs = 5UL * 60UL * 1000UL;       // 5 min floor

// Pomodoro (番茄钟) — tomato red for focus, calm green/blue for breaks.
constexpr uint32_t kPomoFocusColor = 0xE3473C;  // tomato red
constexpr uint32_t kPomoShortColor = 0x27AE60;  // short-break green
constexpr uint32_t kPomoLongColor = 0x2E86DE;   // long-break blue
constexpr int kPomoDefFocusMin = 25;            // classic 25/5/15 x4
constexpr int kPomoDefShortMin = 5;
constexpr int kPomoDefLongMin = 15;
constexpr int kPomoDefSessions = 4;

enum Platform : uint8_t {
  PLATFORM_BILI = 0,
  PLATFORM_DOUYIN = 1,
  PLATFORM_XHS = 2,
  PLATFORM_YT = 3
};
constexpr int kNumPlatforms = 4;
// Home can contain every platform plus Time, Pomodoro and Stocks. This must not
// be sized to kNumPlatforms: doing so corrupts adjacent UI state at tile #5.
constexpr int kMaxHomeTiles = kNumPlatforms + 3;

// Brand-ish accent colours, chosen to read on both dark and light backgrounds.
constexpr uint32_t kBiliPink = 0xFB7299;   // Bilibili pink (not purple)
constexpr uint32_t kDouyinTeal = 0x16D6C6;  // Douyin teal
constexpr uint32_t kXhsRed = 0xFF2442;     // Rednote red
constexpr uint32_t kYtRed = 0xFF0000;      // YouTube red

TFT_eSPI tft;
Preferences prefs;
WebServer webServer(80);   // LAN configuration page
bool webActive = false;
bool webAfterWifi = false;  // wizard: open web config once Wi-Fi connects

enum RgbEffect { RGB_OFF, RGB_BOOT_GREEN, RGB_WIFI_SCAN, RGB_POMO_ALERT };
RgbEffect rgbEffect = RGB_OFF;
uint32_t rgbEffectStartMs = 0;
int rgbLastStep = -1;
lv_obj_t *devLedPreview = nullptr;
volatile bool rgbStateRed = false;
volatile bool rgbStateGreen = false;
volatile bool rgbStateBlue = false;

void rgbSet(bool red, bool green, bool blue) {
  digitalWrite(kLedRedPin, red ? LOW : HIGH);
  digitalWrite(kLedGreenPin, green ? LOW : HIGH);
  digitalWrite(kLedBluePin, blue ? LOW : HIGH);
  rgbStateRed = red;
  rgbStateGreen = green;
  rgbStateBlue = blue;
}

// Called only by the main UI loop. rgbSet() can also run from the Core 0
// network task, so it must never touch LVGL directly (LVGL is not thread-safe).
void updateDevLedPreview() {
  if (devLedPreview) {
    bool red = rgbStateRed;
    bool green = rgbStateGreen;
    bool blue = rgbStateBlue;
    uint32_t color = red && green && blue ? 0xFFFFFF
                     : red && green ? 0xFFFF00
                     : red && blue ? 0xFF00FF
                     : green && blue ? 0x00FFFF
                     : red ? 0xFF0000
                     : green ? 0x00C853
                     : blue ? 0x2979FF
                            : 0x30343A;
    lv_obj_set_style_bg_color(devLedPreview, lv_color_hex(color), 0);
  }
}

void rgbOff() {
  rgbSet(false, false, false);
  rgbEffect = RGB_OFF;
  rgbLastStep = -1;
}

void rgbStartEffect(RgbEffect effect) {
  rgbEffect = effect;
  rgbEffectStartMs = millis();
  rgbLastStep = -1;
}

void rgbStartWifiScan() {
  if (rgbEffect != RGB_POMO_ALERT) rgbStartEffect(RGB_WIFI_SCAN);
}

void rgbStopWifiScan() {
  if (rgbEffect == RGB_WIFI_SCAN) rgbOff();
}

void rgbStartPomoAlert() { rgbStartEffect(RGB_POMO_ALERT); }

void rgbStopPomoAlert() {
  if (rgbEffect == RGB_POMO_ALERT) rgbOff();
}

void serviceRgb() {
  uint32_t elapsed = millis() - rgbEffectStartMs;
  if (rgbEffect == RGB_BOOT_GREEN) {
    if (elapsed >= kBootLedMs) rgbOff();
    else if (rgbLastStep != 0) {
      rgbSet(false, true, false);
      rgbLastStep = 0;
    }
  } else if (rgbEffect == RGB_WIFI_SCAN) {
    int step = (elapsed / kWifiLedStepMs) % 3;
    if (step != rgbLastStep) {
      rgbSet(step == 0, step == 1, step == 2);
      rgbLastStep = step;
    }
  } else if (rgbEffect == RGB_POMO_ALERT) {
    int step = elapsed / kPomoAlertStepMs;
    if (step != rgbLastStep) {
      bool on = (step % 2) == 0;
      rgbSet(on, on, on);  // all channels flash together until start/exit
      rgbLastStep = step;
    }
  }
}

// English-only firmware. The first argument is kept only to avoid touching
// every existing call site; no Chinese font or runtime language switch exists.
const char *T(const char *, const char *en) { return en; }

// Status is stored as a compact code and converted to display text on demand.
enum StatusCode {
  ST_SETACCT = 0,
  ST_TAPREFRESH,
  ST_UPDATED,
  ST_REFRESHING,
  ST_OFFLINE,
  ST_NODATA,
  ST_ERROR
};

const char *statusText(int code) {
  switch (code) {
    case ST_SETACCT: return T("未设置账号", "Set account");
    case ST_TAPREFRESH: return T("点击刷新", "Tap to refresh");
    case ST_UPDATED: return T("已更新", "Updated");
    case ST_REFRESHING: return T("刷新中", "Refreshing");
    case ST_OFFLINE: return T("Wi-Fi 离线", "Wi-Fi offline");
    case ST_NODATA: return T("无数据", "No data");
    default: return T("获取失败", "Error");
  }
}

struct WifiCred {
  String ssid;
  String pass;
};

struct PlatData {
  String account;            // UID / link
  String fans = "--";
  uint64_t num = 0;
  bool hasNum = false;
  int statusCode = ST_SETACCT;
  bool ok = false;
};

WifiCred wifiList[kMaxWifi];
PlatData pdata[kNumPlatforms];
Platform currentPlatform = PLATFORM_BILI;
String connectedSsid;

// Stocks (a single page, global markets via Tencent qt.gtimg.cn -- no key) -----
constexpr int kMaxStocks = 8;
bool stocksEnabled = false;
String stockCodes = "";  // comma/space separated, e.g. "sh000001,usAAPL,hk00700"
int stkN = 0;
String stkLabel[kMaxStocks];
double stkPrice[kMaxStocks] = {0};
double stkPct[kMaxStocks] = {0};
int stkStatus = ST_SETACCT;
bool stockRedUp = false;  // false = green up / red down (default), true = red up
uint32_t stockRefreshMs = kDefaultStockMs;

// Time / clock page
bool timeEnabled = true;          // show the clock page on home
bool timeAuto = true;             // "Set time automatically" via NTP
bool timeShowSec = false;         // HH:MM:SS vs HH:MM
bool timeShowDate = true;         // show the date line
int tzOffsetMin = 480;            // minutes east of UTC; default UTC+8
String ntpServer = "pool.ntp.org";
uint32_t ntpSyncMs = kDefaultNtpSyncMs;
bool devPerf = false;             // FPS/CPU overlay (Settings -> Developer); NOT persisted

// Pomodoro page + focus mode --------------------------------------------------
// Everything in this section is RAM-only. It deliberately never touches NVS,
// so timer use and duration changes cannot contribute to flash wear.
bool pomodoroEnabled = true;          // show the pomodoro page on home
int pomoFocusMin = kPomoDefFocusMin;  // focus length (min)
int pomoShortMin = kPomoDefShortMin;  // short break (min)
int pomoLongMin = kPomoDefLongMin;    // long break (min)
int pomoSessions = kPomoDefSessions;  // focus sessions before a long break
enum PomoPhase { PH_FOCUS, PH_SHORT, PH_LONG };
PomoPhase pomoPhase = PH_FOCUS;
bool pomoRunning = false;             // counting down (vs paused)
bool pomoPhaseStarted = false;        // false = ready; +/- may adjust this phase
bool pomoFocusMode = false;           // full-screen focus view is active
uint32_t pomoPhaseEndMs = 0;          // millis() when the running phase ends
uint32_t pomoPhaseDurationMs = 0;     // selected total for this occurrence
uint32_t pomoRemainMs = 0;            // frozen remaining time while paused
int pomoDoneFocus = 0;                // focus sessions completed this cycle

uint32_t refreshMs = kDefaultRefreshMs;
uint32_t rotateMs = kDefaultRotateMs;
bool autoRefreshOn = true;
bool slideshowOn = true;
bool darkMode = true;
bool setupDone = false;       // first-run wizard completed?
bool enabled[kNumPlatforms] = {true, true, true, true};  // which platforms are shown on the home screen
uint32_t accentColor = 0xFB7299;        // theme accent colour (configurable)

uint32_t lastFetchMs = 0;
uint32_t lastRotateMs = 0;

const char *platformName(Platform p) {
  if (p == PLATFORM_BILI) return "Bilibili";
  if (p == PLATFORM_DOUYIN) return "Douyin";
  if (p == PLATFORM_XHS) return "Rednote";
  return "YouTube";
}

uint32_t platformColor(Platform p) {
  if (p == PLATFORM_BILI) return kBiliPink;
  if (p == PLATFORM_DOUYIN) return kDouyinTeal;
  if (p == PLATFORM_XHS) return kXhsRed;
  return kYtRed;
}

// Douyin & Rednote have no usable public follower API -> not configurable.
bool platformUsable(Platform p) { return p == PLATFORM_BILI || p == PLATFORM_YT; }

// ---------------------------------------------------------------------------
// XPT2046 touch (bit-banged, separate pins from the display SPI)
// ---------------------------------------------------------------------------
uint8_t touchTransfer(uint8_t data) {
  uint8_t received = 0;
  for (uint8_t mask = 0x80; mask; mask >>= 1) {
    digitalWrite(kTouchMosi, (data & mask) ? HIGH : LOW);
    digitalWrite(kTouchClk, HIGH);
    received <<= 1;
    if (digitalRead(kTouchMiso)) received |= 1;
    digitalWrite(kTouchClk, LOW);
  }
  return received;
}

uint16_t readTouchChannel(uint8_t command) {
  digitalWrite(kTouchCs, LOW);
  touchTransfer(command);
  uint16_t value = (static_cast<uint16_t>(touchTransfer(0x00)) << 8) | touchTransfer(0x00);
  digitalWrite(kTouchCs, HIGH);
  return value >> 3;
}

void initTouch() {
  pinMode(kTouchCs, OUTPUT);
  pinMode(kTouchClk, OUTPUT);
  pinMode(kTouchMosi, OUTPUT);
  pinMode(kTouchMiso, INPUT);
  pinMode(kTouchIrq, INPUT_PULLUP);
  digitalWrite(kTouchCs, HIGH);
  digitalWrite(kTouchClk, LOW);
  digitalWrite(kTouchMosi, LOW);
}

bool touchIsDown() { return digitalRead(kTouchIrq) == LOW; }

bool readTouch(int16_t &x, int16_t &y) {
  if (!touchIsDown()) return false;
  uint32_t rawX = 0, rawY = 0;
  for (int i = 0; i < 4; ++i) {
    rawX += readTouchChannel(0xD0);
    rawY += readTouchChannel(0x90);
  }
  rawX /= 4;
  rawY /= 4;
  x = constrain((int)map((int)rawY, kTouchMinY, kTouchMaxY, 0, kScreenW), 0, kScreenW - 1);
  y = constrain((int)map((int)rawX, kTouchMinX, kTouchMaxX, 0, kScreenH), 0, kScreenH - 1);
  return true;
}

// ---------------------------------------------------------------------------
// Persistent storage
// ---------------------------------------------------------------------------
void loadSettings() {
  prefs.begin("lvglv1", true);
  for (int i = 0; i < kMaxWifi; ++i) {
    wifiList[i].ssid = prefs.getString(("s" + String(i)).c_str(), "");
    wifiList[i].pass = prefs.getString(("p" + String(i)).c_str(), "");
  }
  pdata[PLATFORM_BILI].account = prefs.getString("bVal", "");
  pdata[PLATFORM_DOUYIN].account = prefs.getString("dVal", "");
  pdata[PLATFORM_XHS].account = prefs.getString("xVal", "");
  pdata[PLATFORM_YT].account = prefs.getString("yVal", "");
  uint8_t savedPlatform = prefs.getUChar("platform", PLATFORM_BILI);
  currentPlatform = static_cast<Platform>(savedPlatform < kNumPlatforms
                                              ? savedPlatform : PLATFORM_BILI);
  refreshMs = prefs.getUInt("refresh", kDefaultRefreshMs);
  if (refreshMs < kMinRefreshMs) refreshMs = kMinRefreshMs;
  rotateMs = prefs.getUInt("rotate", kDefaultRotateMs);
  if (rotateMs < 2000UL) rotateMs = 2000UL;
  autoRefreshOn = prefs.getBool("autoOn", true);
  slideshowOn = prefs.getBool("showOn", true);
  darkMode = prefs.getBool("dark", true);
  setupDone = prefs.getBool("setup", false);
  enabled[0] = prefs.getBool("en0", true);
  enabled[1] = prefs.getBool("en1", true);
  enabled[2] = prefs.getBool("en2", true);
  enabled[3] = prefs.getBool("en3", true);
  // Douyin & Rednote only expose coarse/blocked data (no usable public API),
  // so they are removed from the UI and never shown.
  enabled[PLATFORM_DOUYIN] = false;
  enabled[PLATFORM_XHS] = false;
  stocksEnabled = prefs.getBool("stkOn", true);
  stockCodes = prefs.getString("stkCodes", "usAAPL,sh600519");  // AAPL + 贵州茅台
  stockRedUp = prefs.getBool("stkRedUp", false);
  stockRefreshMs = prefs.getUInt("stkRefresh", kDefaultStockMs);
  if (stockRefreshMs < kMinRefreshMs) stockRefreshMs = kMinRefreshMs;
  timeEnabled = prefs.getBool("tmOn", true);
  timeAuto = prefs.getBool("tmAuto", true);
  timeShowSec = prefs.getBool("tmSec", false);
  timeShowDate = prefs.getBool("tmDate", true);
  tzOffsetMin = constrain(prefs.getInt("tzMin", 480), -720, 840);
  ntpServer = prefs.getString("ntp", "pool.ntp.org");
  // Migrate the old default without writing NVS during boot.
  if (ntpServer == "time.apple.com") ntpServer = "pool.ntp.org";
  ntpSyncMs = prefs.getUInt("tmSync", kDefaultNtpSyncMs);
  if (ntpSyncMs < kMinNtpSyncMs) ntpSyncMs = kMinNtpSyncMs;
  // Pomodoro settings are intentionally not read from NVS. Each boot starts
  // with the classic defaults, and all changes remain in RAM only.
  pomodoroEnabled = true;
  pomoFocusMin = kPomoDefFocusMin;
  pomoShortMin = kPomoDefShortMin;
  pomoLongMin = kPomoDefLongMin;
  pomoSessions = kPomoDefSessions;
  // devPerf (FPS/CPU overlay) is intentionally NOT persisted: runtime-only, off each boot.
  stkStatus = stockCodes.length() ? ST_TAPREFRESH : ST_SETACCT;
  accentColor = prefs.getUInt("accent", 0xFB7299);
  prefs.end();
  for (int i = 0; i < kNumPlatforms; ++i) {
    pdata[i].statusCode = pdata[i].account.length() == 0 ? ST_SETACCT : ST_TAPREFRESH;
  }
}

void saveSettings() {
  prefs.begin("lvglv1", false);
  for (int i = 0; i < kMaxWifi; ++i) {
    prefs.putString(("s" + String(i)).c_str(), wifiList[i].ssid);
    prefs.putString(("p" + String(i)).c_str(), wifiList[i].pass);
  }
  prefs.putString("bVal", pdata[PLATFORM_BILI].account);
  prefs.putString("dVal", pdata[PLATFORM_DOUYIN].account);
  prefs.putString("xVal", pdata[PLATFORM_XHS].account);
  prefs.putString("yVal", pdata[PLATFORM_YT].account);
  prefs.putUChar("platform", currentPlatform);
  prefs.putUInt("refresh", refreshMs);
  prefs.putUInt("rotate", rotateMs);
  prefs.putBool("autoOn", autoRefreshOn);
  prefs.putBool("showOn", slideshowOn);
  prefs.putBool("dark", darkMode);
  prefs.putBool("setup", setupDone);
  prefs.putBool("en0", enabled[0]);
  prefs.putBool("en1", enabled[1]);
  prefs.putBool("en2", enabled[2]);
  prefs.putBool("en3", enabled[3]);
  prefs.putUInt("accent", accentColor);
  prefs.putBool("stkOn", stocksEnabled);
  prefs.putString("stkCodes", stockCodes);
  prefs.putBool("stkRedUp", stockRedUp);
  prefs.putUInt("stkRefresh", stockRefreshMs);
  prefs.putBool("tmOn", timeEnabled);
  prefs.putBool("tmAuto", timeAuto);
  prefs.putBool("tmSec", timeShowSec);
  prefs.putBool("tmDate", timeShowDate);
  prefs.putInt("tzMin", tzOffsetMin);
  prefs.putString("ntp", ntpServer);
  prefs.putUInt("tmSync", ntpSyncMs);
  prefs.end();
}

// Set the local timezone in the C library (POSIX TZ is west-positive, so the
// east-positive offset is negated). Done independently of SNTP so the clock and
// manual time both honour the zone.
void setTzEnv() {
  long west = -(long)tzOffsetMin;  // minutes west of UTC
  char tz[24];
  snprintf(tz, sizeof(tz), "GMT%+ld:%02ld", west / 60, labs(west) % 60);
  setenv("TZ", tz, 1);
  tzset();
}

// Apply timezone + NTP. When "set automatically" is on, start SNTP; when off,
// stop it so a manually-set time is never overwritten.
void applyTimeConfig() {
  if (timeAuto) {
    // Primary is user-editable; two geographically distributed fallbacks make
    // sync robust on both Chinese and US networks.
    configTime((long)tzOffsetMin * 60, 0, ntpServer.c_str(),
               "time.cloudflare.com", "1.pool.ntp.org");
  } else {
    if (sntp_enabled()) sntp_stop();
    setTzEnv();
  }
}

void rememberWifi(const String &ssid, const String &pass) {
  if (ssid.length() == 0) return;
  for (int i = 0; i < kMaxWifi; ++i) {
    if (wifiList[i].ssid == ssid) {
      wifiList[i].pass = pass;
      return;
    }
  }
  for (int i = kMaxWifi - 1; i > 0; --i) wifiList[i] = wifiList[i - 1];
  wifiList[0].ssid = ssid;
  wifiList[0].pass = pass;
}

// ---------------------------------------------------------------------------
// Number formatting + network
// ---------------------------------------------------------------------------
String exactNumber(uint64_t value) {
  String raw(value);
  String out;
  int firstGroup = raw.length() % 3;
  if (firstGroup == 0) firstGroup = 3;
  for (int i = 0; i < (int)raw.length(); ++i) {
    if (i > 0 && (i - firstGroup) % 3 == 0) out += ',';
    out += raw[i];
  }
  return out;
}

bool connectOne(const String &ssid, const String &pass, uint32_t timeoutMs) {
  if (ssid.length() == 0) return false;
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
    serviceRgb();  // keep the five-second boot indication accurate during setup
    delay(200);
  }
  if (WiFi.status() == WL_CONNECTED) {
    connectedSsid = ssid;
    return true;
  }
  return false;
}

bool connectSavedWiFi() {
  for (int i = 0; i < kMaxWifi; ++i) {
    if (wifiList[i].ssid.length() == 0) continue;
    if (connectOne(wifiList[i].ssid, wifiList[i].pass, 5000)) return true;
  }
  return false;
}

bool httpGet(const String &url, String &payload, String &finalUrl, int limit = 60000,
             const char *ua = nullptr) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(12000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setUserAgent(ua ? ua : "Mozilla/5.0 ESP32 Follower Counter");
  if (!http.begin(client, url)) return false;
  int code = http.GET();
  finalUrl = http.getLocation();
  if (finalUrl.length() == 0) finalUrl = url;
  if (code != HTTP_CODE_OK) {
    http.end();
    return false;
  }
  payload = http.getString();
  http.end();
  if ((int)payload.length() > limit) payload = payload.substring(0, limit);
  return true;
}

String extractBetween(const String &s, const String &key) {
  int pos = s.indexOf(key);
  if (pos < 0) return "";
  pos += key.length();
  int end = pos;
  while (end < (int)s.length()) {
    char c = s[end];
    if (c == '&' || c == ';' || c == '"' || c == '\'' || c == '?' || c == '#') break;
    ++end;
  }
  return s.substring(pos, end);
}

uint64_t parseCountAfter(const String &payload, const char *key) {
  int pos = payload.indexOf(key);
  if (pos < 0) return 0;
  pos += strlen(key);
  while (pos < (int)payload.length() && !isDigit(payload[pos])) ++pos;
  uint64_t value = 0;
  while (pos < (int)payload.length() && isDigit(payload[pos])) {
    value = value * 10 + (payload[pos] - '0');
    ++pos;
  }
  return value;
}

void storeFans(Platform p, uint64_t fans) {
  pdata[p].num = fans;
  pdata[p].hasNum = true;
  pdata[p].fans = exactNumber(fans);
  pdata[p].statusCode = ST_UPDATED;
  pdata[p].ok = true;
}

void setError(Platform p, int code) {
  pdata[p].statusCode = code;
  pdata[p].ok = false;
}

bool fetchBilibili() {
  String uid = pdata[PLATFORM_BILI].account;
  uid.trim();
  if (uid.length() == 0) {
    setError(PLATFORM_BILI, ST_SETACCT);
    return false;
  }
  String payload, finalUrl;
  if (!httpGet("https://api.bilibili.com/x/relation/stat?vmid=" + uid + "&jsonp=jsonp", payload, finalUrl)) {
    setError(PLATFORM_BILI, ST_ERROR);
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, payload.c_str())) {
    setError(PLATFORM_BILI, ST_ERROR);
    return false;
  }
  int apiCode = doc["code"] | -1;
  if (apiCode != 0) {
    setError(PLATFORM_BILI, ST_ERROR);
    return false;
  }
  storeFans(PLATFORM_BILI, doc["data"]["follower"] | 0ULL);
  return true;
}

bool fetchDouyin() {
  String src = pdata[PLATFORM_DOUYIN].account;
  src.trim();
  if (src.length() == 0) {
    setError(PLATFORM_DOUYIN, ST_SETACCT);
    return false;
  }
  String secUid = src;
  if (src.indexOf("sec_uid=") >= 0) {
    secUid = extractBetween(src, "sec_uid=");
  } else if (src.startsWith("http")) {
    String payload, finalUrl;
    if (!httpGet(src, payload, finalUrl, 50000)) {
      setError(PLATFORM_DOUYIN, ST_ERROR);
      return false;
    }
    secUid = extractBetween(finalUrl, "sec_uid=");
    if (secUid.length() == 0) secUid = extractBetween(payload, "sec_uid=");
  }
  if (secUid.length() == 0 || secUid.indexOf("http") >= 0) {
    setError(PLATFORM_DOUYIN, ST_ERROR);
    return false;
  }
  String payload, finalUrl;
  if (!httpGet("https://www.iesdouyin.com/web/api/v2/user/info/?sec_uid=" + secUid, payload, finalUrl, 60000)) {
    setError(PLATFORM_DOUYIN, ST_ERROR);
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, payload.c_str()) || !doc["user_info"].is<JsonObject>()) {
    setError(PLATFORM_DOUYIN, ST_NODATA);
    return false;
  }
  storeFans(PLATFORM_DOUYIN, doc["user_info"]["follower_count"] | 0ULL);
  return true;
}

// Parse Xiaohongshu's "fans":"VALUE" string, e.g. "10+", "1234", "1.2万", "10万+".
// XHS only shows a rounded/bucketed count, so this is approximate.
uint64_t parseXhsFans(const String &payload, bool &found) {
  found = false;
  int k = payload.indexOf("\"fans\":\"");
  if (k < 0) return 0;
  k += 8;  // strlen("\"fans\":\"")
  int e = payload.indexOf('"', k);
  if (e < 0) return 0;
  String v = payload.substring(k, e);  // "10+", "1.2万", ...
  found = true;
  double num = 0;
  double frac = 0;
  bool dot = false;
  uint64_t mult = 1;
  for (uint32_t i = 0; i < v.length(); ++i) {
    char c = v[i];
    if (c >= '0' && c <= '9') {
      if (!dot) num = num * 10 + (c - '0');
      else { frac = frac * 10 + (c - '0'); }
    } else if (c == '.') {
      dot = true;
    } else if (v.substring(i).startsWith("万") || c == 'w' || c == 'W') {
      mult = 10000;
      break;
    } else if (v.substring(i).startsWith("亿")) {
      mult = 100000000ULL;
      break;
    }
    // '+' and other chars ignored
  }
  double value = num;
  if (frac > 0) {
    double f = frac;
    while (f >= 1) f /= 10;
    value += f;
  }
  return (uint64_t)(value * (double)mult + 0.5);
}

bool fetchXhs() {
  String src = pdata[PLATFORM_XHS].account;
  src.trim();
  if (src.length() == 0) {
    setError(PLATFORM_XHS, ST_SETACCT);
    return false;
  }
  if (!src.startsWith("http")) {
    setError(PLATFORM_XHS, ST_ERROR);
    return false;
  }
  // A mobile User-Agent makes XHS serve the light mobile page that contains the
  // follower count; the default UA returns a huge desktop page we cannot hold.
  const char *kMobileUa =
      "Mozilla/5.0 (iPhone; CPU iPhone OS 16_0 like Mac OS X) "
      "AppleWebKit/605.1.15 (KHTML, like Gecko) Mobile/15E148";
  String payload, finalUrl;
  if (!httpGet(src, payload, finalUrl, 60000, kMobileUa)) {
    setError(PLATFORM_XHS, ST_ERROR);
    return false;
  }
  bool found = false;
  uint64_t fans = parseXhsFans(payload, found);
  if (!found) {
    setError(PLATFORM_XHS, ST_NODATA);
    return false;
  }
  storeFans(PLATFORM_XHS, fans);  // approximate (XHS only shows a bucketed value)
  return true;
}

bool fetchYoutube() {
  String id = pdata[PLATFORM_YT].account;
  id.trim();
  if (id.length() == 0) {
    setError(PLATFORM_YT, ST_SETACCT);
    return false;
  }
  // socialcounts.org gives a near-exact estimated subscriber count (the official
  // API only returns a rounded number). Account value = the channel id (UC...).
  String payload, finalUrl;
  if (!httpGet("https://api.socialcounts.org/youtube-live-subscriber-count/" + id, payload,
               finalUrl, 4000)) {
    setError(PLATFORM_YT, ST_ERROR);
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, payload.c_str())) {
    setError(PLATFORM_YT, ST_ERROR);
    return false;
  }
  // A valid channel always has a "counters" object (even at 0 subscribers).
  // 404/"Channel Not Found" has no counters -> treat that as an error.
  if (doc["counters"]["estimation"].isNull() && doc["counters"]["api"].isNull()) {
    setError(PLATFORM_YT, ST_ERROR);
    return false;
  }
  uint64_t subs = doc["counters"]["estimation"]["subscriberCount"] | 0ULL;
  if (subs == 0) subs = doc["counters"]["api"]["subscriberCount"] | 0ULL;
  storeFans(PLATFORM_YT, subs);  // 0 subscribers is a valid result
  return true;
}

bool fetchPlatform(Platform p) {
  if (WiFi.status() != WL_CONNECTED && !connectSavedWiFi()) {
    setError(p, ST_OFFLINE);
    return false;
  }
  if (p == PLATFORM_BILI) return fetchBilibili();
  if (p == PLATFORM_DOUYIN) return fetchDouyin();
  if (p == PLATFORM_XHS) return fetchXhs();
  return fetchYoutube();
}

// Normalize a stock code to the Tencent format (sh/sz/bj + 6 digits; us/hk kept).
String normalizeStock(String s) {
  s.trim();
  String low = s;
  low.toLowerCase();
  if (low.startsWith("sh") || low.startsWith("sz") || low.startsWith("bj")) return low;
  if (low.startsWith("us") || low.startsWith("hk")) return s;  // keep ticker case
  bool digits = s.length() == 6;
  for (uint32_t i = 0; i < s.length(); ++i)
    if (s[i] < '0' || s[i] > '9') digits = false;
  if (digits) {
    char h = s[0];
    if (h == '6' || h == '5') return "sh" + s;
    if (h == '0' || h == '3' || h == '1') return "sz" + s;
    if (h == '4' || h == '8') return "bj" + s;
    return "sh" + s;
  }
  return s;
}

// Find v_<code>="...", split on '~', read price (field 3) and prev close (field 4).
bool parseOneStock(const String &payload, const String &code, double &price, double &pct) {
  String key = "v_" + code + "=\"";
  int s = payload.indexOf(key);
  if (s < 0) return false;
  s += key.length();
  int e = payload.indexOf('"', s);
  if (e < 0) return false;
  String v = payload.substring(s, e);
  int field = 0, start = 0;
  double p3 = 0, p4 = 0;
  bool have3 = false, have4 = false;
  for (uint32_t i = 0; i <= v.length(); ++i) {
    if (i == v.length() || v[i] == '~') {
      if (field == 3) { p3 = v.substring(start, i).toDouble(); have3 = true; }
      if (field == 4) { p4 = v.substring(start, i).toDouble(); have4 = true; break; }
      ++field;
      start = i + 1;
    }
  }
  if (!have3) return false;
  price = p3;
  pct = (have4 && p4 > 0) ? (p3 - p4) / p4 * 100.0 : 0.0;
  return true;
}

bool fetchStocks() {
  String codes = stockCodes;
  codes.trim();
  if (codes.length() == 0) { stkStatus = ST_SETACCT; stkN = 0; return false; }
  if (WiFi.status() != WL_CONNECTED && !connectSavedWiFi()) { stkStatus = ST_OFFLINE; return false; }
  codes.replace("\n", ",");
  codes.replace(" ", ",");
  // split into up to kMaxStocks codes
  String raw[kMaxStocks];
  String norm[kMaxStocks];
  int n = 0, start = 0;
  for (uint32_t i = 0; i <= codes.length() && n < kMaxStocks; ++i) {
    if (i == codes.length() || codes[i] == ',') {
      if ((int)i > start) { raw[n] = codes.substring(start, i); norm[n] = normalizeStock(raw[n]); ++n; }
      start = i + 1;
    }
  }
  if (n == 0) { stkStatus = ST_SETACCT; return false; }
  String query;
  for (int i = 0; i < n; ++i) query += (query.length() ? "," : "") + norm[i];
  String payload, finalUrl;
  if (!httpGet("https://qt.gtimg.cn/q=" + query, payload, finalUrl, 40000)) {
    stkStatus = ST_ERROR;
    return false;
  }
  stkN = 0;
  for (int i = 0; i < n; ++i) {
    double price = 0, pct = 0;
    if (parseOneStock(payload, norm[i], price, pct)) {
      stkLabel[stkN] = raw[i];
      stkPrice[stkN] = price;
      stkPct[stkN] = pct;
      ++stkN;
    }
  }
  if (stkN == 0) { stkStatus = ST_NODATA; return false; }
  stkStatus = ST_UPDATED;
  return true;
}

// ---------------------------------------------------------------------------
// LVGL display + input drivers
// ---------------------------------------------------------------------------
lv_disp_draw_buf_t draw_buf;
// Two buffers so LVGL can render the next chunk while DMA pushes the current one.
// Bigger buffer = fewer flush chunks per full-screen redraw (40->80 lines halves
// the chunk count), which is what makes swipes / page transitions feel smooth.
// Allocated on the (DMA-capable) heap in setup() — too big for the static .bss.
constexpr int kBufLines = 80;
lv_color_t *lvBuf = nullptr;
lv_color_t *lvBuf2 = nullptr;

// Async double-buffered flush. The SPI transaction is opened once (in setup),
// so here we only: wait for the PREVIOUS chunk's DMA to finish (frees its buffer),
// queue this chunk's DMA, and immediately tell LVGL we're ready. LVGL then renders
// the next chunk into the *other* buffer while this one is still being pushed over
// SPI -> render and DMA overlap. (The old code called endWrite(), which blocks on
// dmaWait() every chunk, so the two buffers never overlapped and the busy-wait
// looked like ~100% CPU.)
// Developer FPS/CPU overlay (devPerf is declared up top with the settings).
lv_obj_t *perfLabel = nullptr;
volatile uint32_t perfFrames = 0;
volatile uint32_t perfBusyMs = 0;
uint32_t perfWinStart = 0;

// LVGL calls this once per rendered frame: time = CPU render time, px = pixels.
void perfMonitorCb(lv_disp_drv_t *drv, uint32_t time_ms, uint32_t px) {
  perfFrames++;
  perfBusyMs += time_ms;
}

void dispFlush(lv_disp_drv_t *disp, const lv_area_t *area, lv_color_t *color_p) {
  uint32_t w = area->x2 - area->x1 + 1;
  uint32_t h = area->y2 - area->y1 + 1;
  tft.dmaWait();  // previous transfer done? (only stalls for the un-overlapped tail)
  tft.setAddrWindow(area->x1, area->y1, w, h);
  tft.pushPixelsDMA((uint16_t *)&color_p->full, w * h);  // queue, returns immediately
  lv_disp_flush_ready(disp);
}

void touchRead(lv_indev_drv_t *drv, lv_indev_data_t *data) {
  int16_t x = 0, y = 0;
  if (readTouch(x, y)) {
    data->state = LV_INDEV_STATE_PRESSED;
    data->point.x = x;
    data->point.y = y;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

// ---------------------------------------------------------------------------
// UI state
// ---------------------------------------------------------------------------
lv_obj_t *scrHome = nullptr;
lv_obj_t *tileView = nullptr;
lv_obj_t *tileObj[kMaxHomeTiles] = {};
lv_obj_t *lblName[kNumPlatforms] = {nullptr, nullptr, nullptr, nullptr};
lv_obj_t *lblNum[kNumPlatforms] = {nullptr, nullptr, nullptr, nullptr};
lv_obj_t *lblFollowers[kNumPlatforms] = {nullptr, nullptr, nullptr, nullptr};
lv_obj_t *lblStatus[kNumPlatforms] = {nullptr, nullptr, nullptr, nullptr};
lv_obj_t *barAccent[kNumPlatforms] = {nullptr, nullptr, nullptr, nullptr};
bool uiReady = false;

// Home only shows the enabled platforms; tilePlatform maps tile index -> platform.
Platform tilePlatform[kMaxHomeTiles] = {};
int tileCount = 3;
bool homeNeedsRebuild = false;

// First-run wizard
bool wizardMode = false;
lv_obj_t *wizardBtnLabel[kNumPlatforms] = {nullptr, nullptr, nullptr, nullptr};
lv_obj_t *wizardHint = nullptr;

// Async Wi-Fi scan/connect (so the UI never blocks; a spinner shows progress).
enum WifiOp { WIFI_IDLE, WIFI_WAIT_FETCH, WIFI_SCANNING, WIFI_CONNECTING };
WifiOp wifiOp = WIFI_IDLE;
uint32_t wifiOpStart = 0;
String connSsid, connPass;
lv_obj_t *wifiScrRef = nullptr;
lv_obj_t *wifiSpinner = nullptr;
lv_obj_t *wifiInfo = nullptr;
lv_obj_t *connOverlay = nullptr;

// Shared style that forces our UI font. The default theme does NOT apply its
// font to the base screen style, so without this every label falls back to
// LV_FONT_DEFAULT and Chinese shows as boxes.
lv_style_t styleFont;

// UI font = Montserrat (pretty Latin + LVGL icon glyphs) with the Chinese
// subset font as a fallback, so English/icons stay nice and 中文 still renders.
lv_font_t fontUI;

// Routing for the shared text-input screen.
enum InputTarget { INPUT_NONE, INPUT_WIFI_PASS, INPUT_ACCOUNT, INPUT_STOCKS, INPUT_NTP };
InputTarget inputTarget = INPUT_NONE;
Platform inputPlatform = PLATFORM_BILI;
String pendingSsid;

// Stocks page UI (each row spans the full width: code left, value right)
lv_obj_t *stockTile = nullptr;
lv_obj_t *stkCodeLbl[kMaxStocks] = {};
lv_obj_t *stkValLbl[kMaxStocks] = {};
lv_obj_t *stkStatusLbl = nullptr;
bool currentIsStocks = false;
bool currentIsTime = false;
bool currentIsPomo = false;
int currentTileIdx = 0;
int tileKind[kMaxHomeTiles] = {0};  // 0=follower, 1=stocks, 2=time, 3=pomodoro
static_assert(kMaxHomeTiles >= kNumPlatforms + 3, "home tile arrays are too small");
void refreshStocks();
void updateStockTile();
void updateTimeTile();
void applyTimeConfig();
void updatePomoUI();
void openPomoFocus();

// Time / clock page UI handles (data vars are declared up top with the settings)
lv_obj_t *timeTile = nullptr;
lv_obj_t *timeClockLbl = nullptr; // big HH:MM(:SS), single size
lv_obj_t *timeDateLbl = nullptr;
lv_obj_t *timeTzLbl = nullptr;
lv_obj_t *timeStatusLbl = nullptr;
lv_obj_t *ntpCfgLabel = nullptr;  // value label on the NTP config button
lv_obj_t *timeNtpRow = nullptr;   // NTP+sync row (hidden when manual)
lv_obj_t *timeManualBtn = nullptr;// "Set time manually" (hidden when automatic)
uint32_t lastNtpMs = 0;

// Pomodoro UI handles. The home tile is a compact preview; the focus view is a
// separate full-screen screen (so the tileview / slideshow can't intrude).
lv_obj_t *pomoTile = nullptr;
lv_obj_t *pomoTileBar = nullptr;
lv_obj_t *pomoTileArc = nullptr;     // ring on the home tile
lv_obj_t *pomoTileTime = nullptr;    // MM:SS on the home tile
lv_obj_t *pomoTileSub = nullptr;     // "Focus 25 | Break 5"
lv_obj_t *pomoTileStartBtn = nullptr;
lv_obj_t *pomoFocusScr = nullptr;    // full-screen focus view (nullptr when closed)
lv_obj_t *pomoFocusArc = nullptr;
lv_obj_t *pomoFocusTime = nullptr;
lv_obj_t *pomoFocusState = nullptr;
lv_obj_t *pomoFocusDots = nullptr;
lv_obj_t *pomoFocusLeftBtn = nullptr;
lv_obj_t *pomoFocusLeftLbl = nullptr;
lv_obj_t *pomoFocusPauseBtn = nullptr;
lv_obj_t *pomoFocusPauseLbl = nullptr;
lv_obj_t *pomoFocusRightBtn = nullptr;
lv_obj_t *pomoFocusRightLbl = nullptr;

void applyTheme() {
  lv_disp_t *d = lv_disp_get_default();
  lv_theme_t *th = lv_theme_default_init(d, lv_color_hex(accentColor),
                                         lv_palette_main(LV_PALETTE_GREY), darkMode,
                                         &fontUI);
  lv_disp_set_theme(d, th);
  lv_obj_report_style_change(nullptr);
}

// Create a screen that inherits the shared English UI font.
lv_obj_t *makeScreen() {
  lv_obj_t *scr = lv_obj_create(NULL);
  lv_obj_add_style(scr, &styleFont, 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
  return scr;
}

uint32_t statusColor(const PlatData &d) {
  if (d.ok) return darkMode ? 0xB0B0B0 : 0x606060;
  return 0xFF8A00;  // orange-ish for not-yet / error
}

void setNumberStatic(Platform p, const String &s);  // defined in the split-flap block

void refreshPlatformLabels(Platform p) {
  if (!uiReady) return;
  setNumberStatic(p, pdata[p].fans);
  lv_label_set_text(lblStatus[p], statusText(pdata[p].statusCode));
  lv_obj_set_style_text_color(lblStatus[p], lv_color_hex(statusColor(pdata[p])), 0);
}

// Split-flap number display -------------------------------------------------
// The big number is a row of fixed-width per-character cells (lblNum[p] is the
// flex container). On an update only the digits that changed flip; each one
// rolls through the intermediate digits (so 42->49 visibly shows 3,4,..,9) in
// the correct direction (up for an increase, down for a decrease), with a
// vertical slide between every step.
constexpr int kMaxCells = 16;
constexpr int kCellDigitW = 30;
constexpr int kCellCommaW = 14;
lv_obj_t *numCell[kNumPlatforms][kMaxCells] = {};
int cellOld[kNumPlatforms][kMaxCells] = {};    // start digit of a flipping cell
int cellSteps[kNumPlatforms][kMaxCells] = {};  // digits to travel (0 = static cell)
int cellN[kNumPlatforms] = {0, 0, 0, 0};
int cellDir[kNumPlatforms] = {1, 1, 1, 1};

void buildNumberCells(Platform p, const String &s) {
  if (!lblNum[p]) return;
  lv_obj_clean(lblNum[p]);
  int n = (int)s.length();
  if (n > kMaxCells) n = kMaxCells;
  cellN[p] = n;
  for (int i = 0; i < n; ++i) {
    bool digit = (s[i] >= '0' && s[i] <= '9');
    lv_obj_t *c = lv_label_create(lblNum[p]);
    lv_obj_set_style_text_font(c, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(c, lv_color_hex(platformColor(p)), 0);
    lv_obj_set_width(c, digit ? kCellDigitW : kCellCommaW);  // fixed -> no reflow jitter
    lv_obj_set_style_text_align(c, LV_TEXT_ALIGN_CENTER, 0);
    char t[2] = {s[i], 0};
    lv_label_set_text(c, t);
    numCell[p][i] = c;
    cellSteps[p][i] = 0;
  }
}

// Show a number with no animation (rebuild the row if the length changed).
void setNumberStatic(Platform p, const String &s) {
  if (!lblNum[p]) return;
  if ((int)s.length() != cellN[p]) { buildNumberCells(p, s); return; }
  for (int i = 0; i < cellN[p]; ++i) {
    char t[2] = {s[i], 0};
    lv_label_set_text(numCell[p][i], t);
    lv_obj_set_style_translate_y(numCell[p][i], 0, 0);
    cellSteps[p][i] = 0;
  }
}

void setCellDigit(lv_obj_t *c, int d) {
  char t[2] = {(char)('0' + d), 0};
  lv_label_set_text(c, t);
}

// Per-frame driver (var = lblNum[p]); flips each non-static cell.
void flipFrame(void *var, int32_t prog) {
  int p = -1;
  for (int i = 0; i < kNumPlatforms; ++i)
    if (lblNum[i] == (lv_obj_t *)var) { p = i; break; }
  if (p < 0) return;
  const int H = 24;
  int dir = cellDir[p];
  for (int i = 0; i < cellN[p]; ++i) {
    int S = cellSteps[p][i];
    if (S <= 0) continue;
    lv_obj_t *c = numCell[p][i];
    if (prog >= 1000) {
      setCellDigit(c, (((cellOld[p][i] + dir * S) % 10) + 10) % 10);
      lv_obj_set_style_translate_y(c, 0, 0);
      continue;
    }
    float f = (prog / 1000.0f) * S;
    int sub = (int)f;
    float frac = f - sub;
    int subN = (sub < S) ? sub + 1 : S;
    int dCur = (((cellOld[p][i] + dir * sub) % 10) + 10) % 10;
    int dNext = (((cellOld[p][i] + dir * subN) % 10) + 10) % 10;
    int d, ty;
    if (frac < 0.5f) { d = dCur; ty = (int)(-dir * H * (frac * 2.0f)); }
    else { d = dNext; ty = (int)(dir * H * (1.0f - (frac - 0.5f) * 2.0f)); }
    setCellDigit(c, d);
    lv_obj_set_style_translate_y(c, ty, 0);
  }
}

void rollNumber(Platform p, uint64_t from, uint64_t to) {
  if (!uiReady || !lblNum[p]) return;
  String oldS = exactNumber(from);
  String newS = exactNumber(to);
  bool sameLen = (oldS.length() == newS.length());
  buildNumberCells(p, newS);  // cells laid out for the final string
  cellDir[p] = (!sameLen || to >= from) ? 1 : -1;
  bool any = false;
  for (int i = 0; i < cellN[p]; ++i) {
    char nc = newS[i];
    if (nc < '0' || nc > '9') { cellSteps[p][i] = 0; continue; }  // comma: static
    int startD = (sameLen && oldS[i] >= '0' && oldS[i] <= '9') ? (oldS[i] - '0') : 0;
    int n2 = nc - '0';
    if (startD == n2) { cellSteps[p][i] = 0; continue; }  // unchanged digit
    cellOld[p][i] = startD;
    cellSteps[p][i] = (cellDir[p] > 0) ? ((n2 - startD + 10) % 10) : ((startD - n2 + 10) % 10);
    setCellDigit(numCell[p][i], startD);  // start from the old digit
    any = true;
  }
  if (!any) return;
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, lblNum[p]);
  lv_anim_set_exec_cb(&a, flipFrame);
  lv_anim_set_values(&a, 0, 1000);
  lv_anim_set_time(&a, 1100);
  lv_anim_set_path_cb(&a, lv_anim_path_linear);
  lv_anim_start(&a);
}

// Async fetch: a single persistent task on Core 0 does the blocking network
// call (so the LVGL UI on Core 1 stays responsive). It is created once at boot
// and triggered by a task notification, which avoids per-fetch heap churn and
// leaves the heap as free for the TLS handshake as the old blocking version.
volatile bool g_fetchBusy = false;
volatile bool g_fetchDone = false;
Platform g_fetchP = PLATFORM_BILI;
uint64_t g_fetchFrom = 0;
bool g_fetchRoll = false;
volatile bool g_fetchOk = false;
volatile bool g_isStockFetch = false;
TaskHandle_t fetchTaskH = nullptr;

void fetchTask(void *arg) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // wait for a fetch request
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; ++attempt) {  // retry transient failures
      ok = g_isStockFetch ? fetchStocks() : fetchPlatform(g_fetchP);
      if (!ok) vTaskDelay(pdMS_TO_TICKS(500));
    }
    g_fetchOk = ok;
    g_fetchDone = true;
  }
}

void refreshPlatform(Platform p, bool roll) {
  if (g_fetchBusy || !fetchTaskH) return;  // one fetch at a time
  g_isStockFetch = false;
  g_fetchFrom = pdata[p].hasNum ? pdata[p].num : 0;
  g_fetchP = p;
  g_fetchRoll = roll;
  pdata[p].statusCode = ST_REFRESHING;
  pdata[p].ok = false;
  refreshPlatformLabels(p);  // show "Refreshing" + the old number
  g_fetchBusy = true;
  g_fetchDone = false;
  lastFetchMs = millis();
  xTaskNotifyGive(fetchTaskH);  // wake the fetch task
}

void refreshStocks() {
  if (g_fetchBusy || !fetchTaskH) return;
  g_isStockFetch = true;
  stkStatus = ST_REFRESHING;
  updateStockTile();
  g_fetchBusy = true;
  g_fetchDone = false;
  lastFetchMs = millis();
  xTaskNotifyGive(fetchTaskH);
}

// Called from loop() after lv_timer_handler(): apply a finished fetch + roll.
void serviceFetch() {
  if (!g_fetchDone) return;
  g_fetchDone = false;
  if (g_isStockFetch) {
    updateStockTile();
    g_fetchBusy = false;
    return;
  }
  Platform p = g_fetchP;
  if (g_fetchOk && g_fetchRoll && uiReady && lblNum[p]) {
    rollNumber(p, g_fetchFrom, pdata[p].num);  // only changed digits will flip
    lv_label_set_text(lblStatus[p], statusText(pdata[p].statusCode));
    lv_obj_set_style_text_color(lblStatus[p], lv_color_hex(statusColor(pdata[p])), 0);
  } else {
    refreshPlatformLabels(p);
  }
  // Keep refresh requests blocked until the completed result has actually been
  // consumed on the UI core; otherwise a click can overwrite these globals in
  // the small window between task completion and serviceFetch().
  g_fetchBusy = false;
}

void onStocksShown() {
  currentIsStocks = true;
  currentIsTime = false;
  currentIsPomo = false;
  lastRotateMs = millis();
  if (stockCodes.length() > 0 && stkN == 0) refreshStocks();
}

void onTimeShown() {
  currentIsTime = true;
  currentIsStocks = false;
  currentIsPomo = false;
  lastRotateMs = millis();
  updateTimeTile();
}

void onPomoShown() {
  currentIsPomo = true;
  currentIsTime = false;
  currentIsStocks = false;
  lastRotateMs = millis();
  updatePomoUI();
}

// When a platform first becomes visible with no data yet, auto-load it.
// No saveSettings() here: this fires on every slideshow step, and writing NVS
// that often would wear the flash. currentPlatform is persisted on real edits.
void onPlatformShown(Platform p) {
  currentIsStocks = false;
  currentIsTime = false;
  currentIsPomo = false;
  currentPlatform = p;
  lastRotateMs = millis();
  if (pdata[p].account.length() > 0 && !pdata[p].hasNum) {
    refreshPlatform(p, true);
  }
}

// Read the actual LVGL tile instead of trusting cached state. LVGL can emit
// multiple value-change events during a swipe/animation, and the old callback
// occasionally left currentTileIdx/currentIsTime behind the visible page.
int activeHomeTileIndex() {
  if (!tileView) return -1;
  lv_obj_t *active = lv_tileview_get_tile_act(tileView);
  for (int k = 0; k < tileCount; ++k)
    if (active == tileObj[k]) return k;
  return -1;
}

void applyHomeTileIndex(int idx) {
  if (idx < 0 || idx >= tileCount) return;
  currentTileIdx = idx;
  if (tileKind[idx] == 3) onPomoShown();
  else if (tileKind[idx] == 2) onTimeShown();
  else if (tileKind[idx] == 1) onStocksShown();
  else onPlatformShown(tilePlatform[idx]);
}

void syncHomeTileState() {
  int idx = activeHomeTileIndex();
  if (idx >= 0 && idx != currentTileIdx) {
    applyHomeTileIndex(idx);
    Serial.printf("[HOME] active tile=%d kind=%d\n", idx, tileKind[idx]);
  }
}

// ---------------------------------------------------------------------------
// Forward declarations for screens
// ---------------------------------------------------------------------------
void openSettings();
void openWifi();
void openAccountChoose();
void openTextInput(const char *title, const String &initial, lv_keyboard_mode_t mode,
                   InputTarget target, Platform p);
void openRefreshSettings();
void openSlideshow();
void openThemeSettings();
void openReset();
void openSourceConfig(Platform p);
void openStocksConfig();
void openTimeConfig();
void openPomodoroConfig();
void openWizardWelcome();
void wizardGoPlatforms();
void buildHome();
void openPlatformsSelect();
void openColorSelect();
void openWebConfig();

// ---------------------------------------------------------------------------
// Screen navigation (page stack, leak-free)
// ---------------------------------------------------------------------------
std::vector<lv_obj_t *> pageStack;

// Rebuild the home screen if the platform selection changed (deletes the old one).
void ensureHome() {
  if (!homeNeedsRebuild) return;
  homeNeedsRebuild = false;
  lv_obj_t *old = scrHome;
  buildHome();  // creates a fresh scrHome from the current enabled[] set
  if (old && old != lv_scr_act()) lv_obj_del(old);
}

void pushPage(lv_obj_t *scr) {
  pageStack.push_back(scr);
  lv_scr_load_anim(scr, LV_SCR_LOAD_ANIM_OVER_LEFT, 200, 0, false);
}

void popPage() {
  if (pageStack.empty()) {
    ensureHome();
    lv_scr_load_anim(scrHome, LV_SCR_LOAD_ANIM_OVER_RIGHT, 200, 0, false);
    return;
  }
  pageStack.pop_back();                 // leaving the active page
  if (pageStack.empty()) ensureHome();  // returning home: maybe rebuild
  lv_obj_t *dest = pageStack.empty() ? scrHome : pageStack.back();
  lv_scr_load_anim(dest, LV_SCR_LOAD_ANIM_OVER_RIGHT, 200, 0, true);  // del active
}

// Jump straight back to home, cleaning up every stacked page.
void goHomeClean() {
  ensureHome();
  lv_obj_t *active = lv_scr_act();
  for (lv_obj_t *s : pageStack)
    if (s != active) lv_obj_del(s);
  pageStack.clear();
  if (active == scrHome) return;
  lv_scr_load_anim(scrHome, LV_SCR_LOAD_ANIM_OVER_RIGHT, 200, 0, true);
}

void backCb(lv_event_t *e) { popPage(); }

// A standard top header with a back button + title.
lv_obj_t *makeHeader(lv_obj_t *scr, const char *title) {
  lv_obj_t *bar = lv_obj_create(scr);
  lv_obj_set_size(bar, kScreenW, 40);
  lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_radius(bar, 0, 0);
  lv_obj_set_style_border_width(bar, 0, 0);
  lv_obj_set_style_pad_all(bar, 4, 0);
  lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *btn = lv_btn_create(bar);
  lv_obj_set_size(btn, 56, 32);
  lv_obj_align(btn, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_add_event_cb(btn, backCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *l = lv_label_create(btn);
  lv_label_set_text(l, LV_SYMBOL_LEFT);
  lv_obj_center(l);

  lv_obj_t *t = lv_label_create(bar);
  lv_label_set_text(t, title);
  lv_obj_align(t, LV_ALIGN_CENTER, 0, 0);
  return bar;
}

// ---------------------------------------------------------------------------
// Home screen (tileview)
// ---------------------------------------------------------------------------
void numberClickedCb(lv_event_t *e) {
  Platform p = (Platform)(intptr_t)lv_event_get_user_data(e);
  if (pdata[p].account.length() == 0) {
    openAccountChoose();
  } else {
    refreshPlatform(p, true);
  }
}

void gearClickedCb(lv_event_t *e) { openSettings(); }

// Pen icon next to the gear: jump straight to the settings of whatever page is
// currently on screen.
void editCurrentCb(lv_event_t *e) {
  int idx = activeHomeTileIndex();
  if (idx < 0) idx = currentTileIdx;
  if (idx >= 0 && idx < tileCount) {
    if (tileKind[idx] == 2) openTimeConfig();
    else if (tileKind[idx] == 3) openPomodoroConfig();
    else if (tileKind[idx] == 1) openStocksConfig();
    else openSourceConfig(tilePlatform[idx]);
  }
}

void tileChangedCb(lv_event_t *e) {
  syncHomeTileState();
}

void buildTile(int tileIdx, Platform p) {
  int i = (int)p;  // label arrays are indexed by platform
  lv_obj_t *tile = lv_tileview_add_tile(tileView, tileIdx, 0, LV_DIR_HOR);
  tileObj[tileIdx] = tile;
  lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);

  // top accent bar
  lv_obj_t *bar = lv_obj_create(tile);
  lv_obj_set_size(bar, kScreenW, 5);
  lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_radius(bar, 0, 0);
  lv_obj_set_style_border_width(bar, 0, 0);
  lv_obj_set_style_pad_all(bar, 0, 0);
  lv_obj_set_style_bg_color(bar, lv_color_hex(platformColor(p)), 0);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
  barAccent[i] = bar;

  // platform name (top-left)
  lv_obj_t *name = lv_label_create(tile);
  lv_label_set_text(name, platformName(p));
  lv_obj_set_style_text_font(name, &lv_font_montserrat_20, 0);
  lv_obj_align(name, LV_ALIGN_TOP_LEFT, 6, 16);
  lblName[i] = name;

  // big number = a centred flex row of per-character cells (for split-flap flips)
  lv_obj_t *num = lv_obj_create(tile);
  lv_obj_remove_style_all(num);
  lv_obj_set_size(num, kScreenW, 58);
  lv_obj_align(num, LV_ALIGN_CENTER, 0, -18);
  lv_obj_set_flex_flow(num, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(num, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(num, 0, 0);
  lv_obj_clear_flag(num, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(num, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(num, numberClickedCb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
  lblNum[i] = num;
  cellN[i] = 0;
  buildNumberCells(p, pdata[p].fans);

  // "followers" label
  lv_obj_t *fl = lv_label_create(tile);
  lv_label_set_text(fl, T("粉丝", "followers"));
  lv_obj_set_style_text_font(fl, &lv_font_montserrat_16, 0);
  lv_obj_align(fl, LV_ALIGN_CENTER, 0, 24);
  lblFollowers[i] = fl;

  // status (bottom)
  lv_obj_t *st = lv_label_create(tile);
  lv_label_set_text(st, statusText(pdata[p].statusCode));
  lv_obj_set_style_text_font(st, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(st, lv_color_hex(statusColor(pdata[p])), 0);
  lv_obj_align(st, LV_ALIGN_BOTTOM_MID, 0, -14);
  lblStatus[i] = st;
}

void stockClickedCb(lv_event_t *e) { refreshStocks(); }

uint32_t stockThemeColor() { return stockRedUp ? 0xF5333F : 0x2E9E4F; }

lv_obj_t *stkBar = nullptr;

void updateStockTile() {
  if (!stkStatusLbl) return;
  if (stkBar) lv_obj_set_style_bg_color(stkBar, lv_color_hex(stockThemeColor()), 0);
  for (int i = 0; i < kMaxStocks; ++i) {
    if (!stkCodeLbl[i]) continue;
    if (i < stkN) {
      lv_label_set_text(stkCodeLbl[i], stkLabel[i].c_str());
      char val[40];
      snprintf(val, sizeof(val), "%.2f   %+.2f%%", stkPrice[i], stkPct[i]);
      lv_label_set_text(stkValLbl[i], val);
      bool up = stkPct[i] >= 0;
      uint32_t col = (up == stockRedUp) ? 0xF5333F : 0x2E9E4F;
      lv_obj_set_style_text_color(stkValLbl[i], lv_color_hex(col), 0);
      lv_obj_clear_flag(stkCodeLbl[i], LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(stkValLbl[i], LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_add_flag(stkCodeLbl[i], LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(stkValLbl[i], LV_OBJ_FLAG_HIDDEN);
    }
  }
  lv_label_set_text(stkStatusLbl, statusText(stkStatus));
}

void buildStockTile(int tileIdx) {
  lv_obj_t *tile = lv_tileview_add_tile(tileView, tileIdx, 0, LV_DIR_HOR);
  tileObj[tileIdx] = tile;
  stockTile = tile;
  lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(tile, stockClickedCb, LV_EVENT_CLICKED, NULL);

  stkBar = lv_obj_create(tile);
  lv_obj_set_size(stkBar, kScreenW, 5);
  lv_obj_align(stkBar, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_radius(stkBar, 0, 0);
  lv_obj_set_style_border_width(stkBar, 0, 0);
  lv_obj_set_style_pad_all(stkBar, 0, 0);
  lv_obj_set_style_bg_color(stkBar, lv_color_hex(stockThemeColor()), 0);
  lv_obj_set_style_bg_opa(stkBar, LV_OPA_COVER, 0);

  lv_obj_t *title = lv_label_create(tile);
  lv_label_set_text(title, "Stocks");
  lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
  // keep the title in the default theme color (white) like the follower pages;
  // the accent color lives on the bar only.
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 10, 14);

  // Each row spans the full width: code on the left, price + change% on the right.
  for (int i = 0; i < kMaxStocks; ++i) {
    int y = 46 + i * 24;
    lv_obj_t *code = lv_label_create(tile);
    lv_obj_set_style_text_font(code, &lv_font_montserrat_18, 0);
    lv_obj_align(code, LV_ALIGN_TOP_LEFT, 10, y);
    lv_obj_add_flag(code, LV_OBJ_FLAG_HIDDEN);
    stkCodeLbl[i] = code;
    lv_obj_t *val = lv_label_create(tile);
    lv_obj_set_style_text_font(val, &lv_font_montserrat_18, 0);
    lv_obj_align(val, LV_ALIGN_TOP_RIGHT, -10, y);
    lv_obj_add_flag(val, LV_OBJ_FLAG_HIDDEN);
    stkValLbl[i] = val;
  }
  stkStatusLbl = lv_label_create(tile);
  lv_obj_set_style_text_font(stkStatusLbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(stkStatusLbl, lv_color_hex(0xFF8A00), 0);
  lv_obj_align(stkStatusLbl, LV_ALIGN_BOTTOM_MID, 0, -8);
  updateStockTile();
}

// Cached last-shown strings, so updateTimeTile() (called ~4x/s) only repaints a
// label when its text actually changed — at HH:MM that's once a minute, not 4x/s.
char tmCacheClk[12] = "\x01";
char tmCacheDate[40] = "\x01";
char tmCacheTz[20] = "\x01";
char tmCacheStatus[12] = "\x01";

static void setLblCached(lv_obj_t *l, const char *s, char *cache, size_t n) {
  if (strncmp(cache, s, n) == 0) return;  // unchanged -> no invalidate, no redraw
  strncpy(cache, s, n);
  cache[n - 1] = '\0';
  lv_label_set_text(l, s);
}

void updateTimeTile() {
  if (!timeClockLbl) return;
  time_t now = time(nullptr);
  bool synced = now > 1700000000;  // a real date has been set (~2023-11+)
  struct tm ti;
  localtime_r(&now, &ti);

  char clk[12];
  if (!synced) strcpy(clk, "--:--");
  else if (timeShowSec) snprintf(clk, sizeof(clk), "%02d:%02d:%02d", ti.tm_hour, ti.tm_min, ti.tm_sec);
  else snprintf(clk, sizeof(clk), "%02d:%02d", ti.tm_hour, ti.tm_min);
  setLblCached(timeClockLbl, clk, tmCacheClk, sizeof(tmCacheClk));

  char d[40] = "";
  if (synced && timeShowDate) {
    static const char *wd[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *mo[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    snprintf(d, sizeof(d), "%s, %s %d %d", wd[ti.tm_wday], mo[ti.tm_mon], ti.tm_mday,
             ti.tm_year + 1900);
  }
  setLblCached(timeDateLbl, d, tmCacheDate, sizeof(tmCacheDate));

  int am = tzOffsetMin < 0 ? -tzOffsetMin : tzOffsetMin;
  char tz[20];
  snprintf(tz, sizeof(tz), "UTC%c%d:%02d", tzOffsetMin < 0 ? '-' : '+', am / 60, am % 60);
  setLblCached(timeTzLbl, tz, tmCacheTz, sizeof(tmCacheTz));
  const char *st = !timeAuto ? "manual" : (synced ? "auto" : "syncing...");
  setLblCached(timeStatusLbl, st, tmCacheStatus, sizeof(tmCacheStatus));
}

void buildTimeTile(int tileIdx) {
  lv_obj_t *tile = lv_tileview_add_tile(tileView, tileIdx, 0, LV_DIR_HOR);
  tileObj[tileIdx] = tile;
  timeTile = tile;
  lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
  // labels are recreated below -> invalidate the text cache so the first
  // updateTimeTile() actually paints them.
  tmCacheClk[0] = tmCacheDate[0] = tmCacheTz[0] = tmCacheStatus[0] = '\x01';

  lv_obj_t *bar = lv_obj_create(tile);
  lv_obj_set_size(bar, kScreenW, 5);
  lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_radius(bar, 0, 0);
  lv_obj_set_style_border_width(bar, 0, 0);
  lv_obj_set_style_pad_all(bar, 0, 0);
  lv_obj_set_style_bg_color(bar, lv_color_hex(accentColor), 0);  // theme accent
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);

  lv_obj_t *title = lv_label_create(tile);
  lv_label_set_text(title, "Time");
  lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 10, 14);

  timeClockLbl = lv_label_create(tile);
  lv_obj_set_style_text_font(timeClockLbl, &lv_font_montserrat_48, 0);
  lv_label_set_text(timeClockLbl, "--:--");
  lv_obj_align(timeClockLbl, LV_ALIGN_CENTER, 0, -16);

  timeDateLbl = lv_label_create(tile);
  lv_obj_set_style_text_font(timeDateLbl, &lv_font_montserrat_18, 0);
  lv_label_set_text(timeDateLbl, "");
  lv_obj_align(timeDateLbl, LV_ALIGN_CENTER, 0, 34);

  timeTzLbl = lv_label_create(tile);
  lv_obj_set_style_text_font(timeTzLbl, &lv_font_montserrat_14, 0);
  lv_obj_align(timeTzLbl, LV_ALIGN_BOTTOM_LEFT, 10, -10);

  timeStatusLbl = lv_label_create(tile);
  lv_obj_set_style_text_font(timeStatusLbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(timeStatusLbl, lv_color_hex(0x999999), 0);
  lv_obj_align(timeStatusLbl, LV_ALIGN_BOTTOM_RIGHT, -10, -10);

  updateTimeTile();
}

// ---------------------------------------------------------------------------
// Pomodoro (番茄钟): focus / break timer with a full-screen focus mode.
// ---------------------------------------------------------------------------
uint32_t pomoPhaseColor() {
  switch (pomoPhase) {
    case PH_SHORT: return kPomoShortColor;
    case PH_LONG: return kPomoLongColor;
    default: return kPomoFocusColor;
  }
}

const char *pomoPhaseName() {
  switch (pomoPhase) {
    case PH_SHORT: return "Short Break";
    case PH_LONG: return "Long Break";
    default: return "Focus";
  }
}

uint32_t pomoPhaseTotalMs() {
  int m = pomoPhase == PH_SHORT ? pomoShortMin : pomoPhase == PH_LONG ? pomoLongMin : pomoFocusMin;
  return (uint32_t)m * 60UL * 1000UL;
}

// Milliseconds left in the current phase (live when running, frozen when paused).
uint32_t pomoRemainingMs() {
  if (!pomoRunning) return pomoRemainMs;
  // Signed subtraction is safe across millis() wrapping (all supported phases
  // are far shorter than the 24.8-day signed comparison window).
  int32_t left = (int32_t)(pomoPhaseEndMs - millis());
  return left <= 0 ? 0 : (uint32_t)left;
}

// Load a phase fresh (full duration), not yet running.
void pomoLoadPhase(PomoPhase ph) {
  pomoPhase = ph;
  pomoPhaseDurationMs = pomoPhaseTotalMs();
  pomoRemainMs = pomoPhaseDurationMs;
  pomoRunning = false;
  pomoPhaseStarted = false;
}

void pomoBeginRunning() {
  rgbStopPomoAlert();  // starting the next phase acknowledges the completion alert
  pomoPhaseEndMs = millis() + pomoRemainMs;
  pomoRunning = true;
  pomoPhaseStarted = true;
}

// Move to the next phase, ready but stopped. Advancing from Focus (whether the
// timer expired or the user tapped Next) consumes one session; Stop is the
// separate action that resets the cycle. Every new phase reloads its configured
// default before the user optionally adjusts this occurrence with +/-.
void pomoAdvancePhase(bool completed) {
  if (pomoPhase == PH_FOCUS) {
    pomoDoneFocus++;
    bool longBreak = (pomoSessions > 0) && (pomoDoneFocus > 0) &&
                     (pomoDoneFocus % pomoSessions == 0);
    pomoLoadPhase(longBreak ? PH_LONG : PH_SHORT);
  } else {
    pomoLoadPhase(PH_FOCUS);  // back to work after any break
  }
  updatePomoUI();
  if (completed) rgbStartPomoAlert();
}

void pomoFmt(uint32_t ms, char *buf, size_t n) {
  uint32_t totalSec = (ms + 999) / 1000;  // round up so it shows 25:00 not 24:59
  snprintf(buf, n, "%02lu:%02lu", (unsigned long)(totalSec / 60), (unsigned long)(totalSec % 60));
}

// Refresh whichever pomodoro views currently exist (home tile + focus screen).
void updatePomoUI() {
  uint32_t total = pomoPhaseDurationMs ? pomoPhaseDurationMs : pomoPhaseTotalMs();
  uint32_t remain = pomoRemainingMs();
  int pct = total ? (int)((remain * 100UL) / total) : 0;  // depleting ring
  char mmss[8];
  pomoFmt(remain, mmss, sizeof(mmss));
  uint32_t col = pomoPhaseColor();

  if (pomoTileTime) {
    lv_label_set_text(pomoTileTime, mmss);
    if (pomoTileBar)
      lv_obj_set_style_bg_color(pomoTileBar, lv_color_hex(col), 0);
    if (pomoTileArc) {
      lv_arc_set_value(pomoTileArc, pct);
      lv_obj_set_style_arc_color(pomoTileArc, lv_color_hex(col), LV_PART_INDICATOR);
    }
    if (pomoTileStartBtn)
      lv_obj_set_style_bg_color(pomoTileStartBtn, lv_color_hex(col), 0);
    if (pomoTileSub) {
      char sub[40];
      snprintf(sub, sizeof(sub), "Focus %d  |  Break %d", pomoFocusMin, pomoShortMin);
      lv_label_set_text(pomoTileSub, sub);
    }
  }

  if (pomoFocusScr) {
    if (pomoFocusTime) lv_label_set_text(pomoFocusTime, mmss);
    if (pomoFocusArc) {
      lv_arc_set_value(pomoFocusArc, pct);
      lv_obj_set_style_arc_color(pomoFocusArc, lv_color_hex(col), LV_PART_INDICATOR);
    }
    if (pomoFocusState) {
      lv_label_set_text(pomoFocusState, pomoPhaseName());
      lv_obj_set_style_text_color(pomoFocusState, lv_color_hex(col), 0);
    }
    if (pomoFocusDots) {
      char progress[40];
      int n = pomoSessions > 0 ? pomoSessions : 4;
      int done = pomoSessions > 0 ? (pomoDoneFocus % pomoSessions) : 0;
      // A completed cycle (currently on the long break) shows all sessions.
      if (pomoPhase == PH_LONG && pomoSessions > 0 && pomoDoneFocus > 0 &&
          pomoDoneFocus % pomoSessions == 0)
        done = n;
      if (pomoPhase == PH_FOCUS)
        snprintf(progress, sizeof(progress), "Session %d of %d", done + 1, n);
      else
        snprintf(progress, sizeof(progress), "%d of %d sessions complete", done, n);
      lv_label_set_text(pomoFocusDots, progress);
    }
    if (pomoFocusPauseBtn)
      lv_obj_set_style_bg_color(pomoFocusPauseBtn, lv_color_hex(col), 0);
    if (pomoFocusPauseLbl)
      lv_label_set_text(pomoFocusPauseLbl, pomoRunning ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    if (pomoFocusLeftLbl)
      lv_label_set_text(pomoFocusLeftLbl, pomoPhaseStarted ? LV_SYMBOL_STOP : LV_SYMBOL_MINUS);
    if (pomoFocusRightLbl)
      lv_label_set_text(pomoFocusRightLbl, pomoPhaseStarted ? LV_SYMBOL_NEXT : LV_SYMBOL_PLUS);
  }
}

// Build a non-interactive ring (countdown arc) on a parent, centred at (ox,oy).
lv_obj_t *makePomoArc(lv_obj_t *parent, int dia, int ox, int oy, int width) {
  lv_obj_t *arc = lv_arc_create(parent);
  lv_obj_set_size(arc, dia, dia);
  lv_obj_align(arc, LV_ALIGN_CENTER, ox, oy);
  lv_arc_set_rotation(arc, 270);
  lv_arc_set_bg_angles(arc, 0, 360);
  lv_arc_set_range(arc, 0, 100);
  lv_arc_set_value(arc, 100);
  lv_obj_remove_style(arc, NULL, LV_PART_KNOB);          // no drag knob
  lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_arc_width(arc, width, LV_PART_MAIN);
  lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
  return arc;
}

// --- focus-mode controls ---
void pomoStopCb(lv_event_t *e);  // fwd
void pomoExitFocus();            // fwd

void pomoTogglePauseCb(lv_event_t *e) {
  if (pomoRunning) {
    pomoRemainMs = pomoRemainingMs();  // freeze
    pomoRunning = false;
  } else {
    pomoBeginRunning();
  }
  updatePomoUI();
}

// Adjust only the upcoming occurrence; configured defaults stay unchanged.
void pomoAdjustReady(int deltaMin) {
  if (pomoPhaseStarted) return;
  int maxMin = pomoPhase == PH_FOCUS ? 90 : (pomoPhase == PH_SHORT ? 30 : 60);
  int mins = (int)(pomoPhaseDurationMs / 60000UL) + deltaMin;
  mins = constrain(mins, 1, maxMin);
  pomoPhaseDurationMs = (uint32_t)mins * 60UL * 1000UL;
  pomoRemainMs = pomoPhaseDurationMs;
  updatePomoUI();
}

void pomoLeftCb(lv_event_t *e) {
  if (!pomoPhaseStarted) {
    pomoAdjustReady(-1);
    return;
  }
  pomoRunning = false;
  pomoDoneFocus = 0;
  pomoLoadPhase(PH_FOCUS);
  pomoExitFocus();
}

void pomoRightCb(lv_event_t *e) {
  if (!pomoPhaseStarted) {
    pomoAdjustReady(1);
    return;
  }
  pomoAdvancePhase(false);
}

// Close the full-screen focus view (animated) and return to the home tileview.
void pomoExitFocus() {
  rgbStopPomoAlert();
  pomoFocusMode = false;
  lv_obj_t *dead = pomoFocusScr;
  pomoFocusScr = nullptr;
  pomoFocusArc = pomoFocusTime = pomoFocusState = pomoFocusDots = pomoFocusPauseLbl = nullptr;
  pomoFocusLeftBtn = pomoFocusLeftLbl = pomoFocusPauseBtn = nullptr;
  pomoFocusRightBtn = pomoFocusRightLbl = nullptr;
  if (dead) {
    lv_scr_load_anim(scrHome, LV_SCR_LOAD_ANIM_FADE_ON, 250, 0, true);  // deletes dead
  }
  updatePomoUI();  // refresh the home tile preview
}

void pomoStopCb(lv_event_t *e) {
  pomoRunning = false;
  pomoDoneFocus = 0;
  pomoLoadPhase(PH_FOCUS);  // reset to a fresh focus session
  pomoExitFocus();
}

// Full-screen focus view — entered with a fade (distinct from the page slide).
void openPomoFocus() {
  if (pomoFocusMode) return;
  lv_obj_t *scr = makeScreen();
  pomoFocusScr = scr;
  pomoFocusMode = true;

  // The 156 px ring lives in the upper 158 px of the 240 px screen, leaving a
  // dedicated line for session progress and a separate bottom control row.
  // Keeping text away from the arc is especially important for "Short Break".
  pomoFocusArc = makePomoArc(scr, 156, 0, -40, 9);

  pomoFocusState = lv_label_create(scr);
  lv_obj_set_style_text_font(pomoFocusState, &lv_font_montserrat_16, 0);
  lv_obj_align(pomoFocusState, LV_ALIGN_CENTER, 0, -76);

  pomoFocusTime = lv_label_create(scr);
  lv_obj_set_style_text_font(pomoFocusTime, &lv_font_montserrat_48, 0);
  lv_obj_align(pomoFocusTime, LV_ALIGN_CENTER, 0, -38);

  pomoFocusDots = lv_label_create(scr);
  lv_obj_set_style_text_font(pomoFocusDots, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pomoFocusDots, lv_color_hex(0x999999), 0);
  lv_obj_align(pomoFocusDots, LV_ALIGN_CENTER, 0, 47);

  // Always-available close/reset control, including while a phase is waiting.
  lv_obj_t *close = lv_btn_create(scr);
  lv_obj_set_size(close, 30, 28);
  lv_obj_align(close, LV_ALIGN_TOP_RIGHT, -5, 4);
  lv_obj_set_style_bg_color(close, lv_color_hex(0x555555), 0);
  lv_obj_set_style_shadow_width(close, 0, 0);
  lv_obj_add_event_cb(close, pomoStopCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *cl = lv_label_create(close);
  lv_label_set_text(cl, LV_SYMBOL_CLOSE);
  lv_obj_center(cl);

  // Ready: - / Start / +. Running or paused: Stop / Pause-Resume / Skip.
  pomoFocusLeftBtn = lv_btn_create(scr);
  lv_obj_set_size(pomoFocusLeftBtn, 58, 38);
  lv_obj_align(pomoFocusLeftBtn, LV_ALIGN_BOTTOM_MID, -74, -7);
  lv_obj_set_style_bg_color(pomoFocusLeftBtn, lv_color_hex(0x555555), 0);
  lv_obj_add_event_cb(pomoFocusLeftBtn, pomoLeftCb, LV_EVENT_CLICKED, NULL);
  pomoFocusLeftLbl = lv_label_create(pomoFocusLeftBtn);
  lv_obj_center(pomoFocusLeftLbl);

  pomoFocusPauseBtn = lv_btn_create(scr);
  lv_obj_set_size(pomoFocusPauseBtn, 76, 42);
  lv_obj_align(pomoFocusPauseBtn, LV_ALIGN_BOTTOM_MID, 0, -6);
  lv_obj_set_style_bg_color(pomoFocusPauseBtn, lv_color_hex(pomoPhaseColor()), 0);
  lv_obj_add_event_cb(pomoFocusPauseBtn, pomoTogglePauseCb, LV_EVENT_CLICKED, NULL);
  pomoFocusPauseLbl = lv_label_create(pomoFocusPauseBtn);
  lv_obj_center(pomoFocusPauseLbl);

  pomoFocusRightBtn = lv_btn_create(scr);
  lv_obj_set_size(pomoFocusRightBtn, 58, 38);
  lv_obj_align(pomoFocusRightBtn, LV_ALIGN_BOTTOM_MID, 74, -7);
  lv_obj_set_style_bg_color(pomoFocusRightBtn, lv_color_hex(0x555555), 0);
  lv_obj_add_event_cb(pomoFocusRightBtn, pomoRightCb, LV_EVENT_CLICKED, NULL);
  pomoFocusRightLbl = lv_label_create(pomoFocusRightBtn);
  lv_obj_center(pomoFocusRightLbl);

  updatePomoUI();
  lv_scr_load_anim(scr, LV_SCR_LOAD_ANIM_FADE_ON, 280, 0, false);
}

// "Start" on the home tile opens the ready screen. Countdown begins only when
// the user explicitly presses the centre Play button.
void pomoStartCb(lv_event_t *e) {
  if (!pomoRunning && pomoRemainMs == 0) pomoLoadPhase(PH_FOCUS);
  openPomoFocus();
}

void buildPomoTile(int tileIdx) {
  lv_obj_t *tile = lv_tileview_add_tile(tileView, tileIdx, 0, LV_DIR_HOR);
  tileObj[tileIdx] = tile;
  pomoTile = tile;
  lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);

  pomoTileBar = lv_obj_create(tile);
  lv_obj_set_size(pomoTileBar, kScreenW, 5);
  lv_obj_align(pomoTileBar, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_radius(pomoTileBar, 0, 0);
  lv_obj_set_style_border_width(pomoTileBar, 0, 0);
  lv_obj_set_style_pad_all(pomoTileBar, 0, 0);
  lv_obj_set_style_bg_color(pomoTileBar, lv_color_hex(kPomoFocusColor), 0);
  lv_obj_set_style_bg_opa(pomoTileBar, LV_OPA_COVER, 0);

  lv_obj_t *title = lv_label_create(tile);
  lv_label_set_text(title, "Pomodoro");
  lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 10, 14);

  // ring + countdown on the left, Start button on the right
  pomoTileArc = makePomoArc(tile, 120, -78, 12, 9);

  pomoTileTime = lv_label_create(tile);
  lv_obj_set_style_text_font(pomoTileTime, &lv_font_montserrat_28, 0);
  lv_obj_align(pomoTileTime, LV_ALIGN_CENTER, -78, 12);

  pomoTileSub = lv_label_create(tile);
  lv_obj_set_style_text_font(pomoTileSub, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(pomoTileSub, lv_color_hex(0x999999), 0);
  lv_obj_align(pomoTileSub, LV_ALIGN_BOTTOM_MID, 0, -12);

  pomoTileStartBtn = lv_btn_create(tile);
  lv_obj_set_size(pomoTileStartBtn, 96, 64);
  lv_obj_align(pomoTileStartBtn, LV_ALIGN_CENTER, 78, 6);
  lv_obj_set_style_bg_color(pomoTileStartBtn, lv_color_hex(kPomoFocusColor), 0);
  lv_obj_add_event_cb(pomoTileStartBtn, pomoStartCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *stl = lv_label_create(pomoTileStartBtn);
  lv_label_set_text(stl, LV_SYMBOL_PLAY "  Start");
  lv_obj_center(stl);

  updatePomoUI();
}

void buildHome() {
  scrHome = makeScreen();
  uiReady = false;
  for (int i = 0; i < kNumPlatforms; ++i) {
    lblNum[i] = lblStatus[i] = lblFollowers[i] = lblName[i] = barAccent[i] = nullptr;
  }
  stockTile = nullptr;
  stkStatusLbl = nullptr;
  stkBar = nullptr;
  for (int i = 0; i < kMaxStocks; ++i) { stkCodeLbl[i] = nullptr; stkValLbl[i] = nullptr; }
  timeTile = timeClockLbl = timeDateLbl = timeTzLbl = timeStatusLbl = nullptr;
  timeNtpRow = timeManualBtn = nullptr;
  pomoTile = pomoTileBar = pomoTileArc = pomoTileTime = pomoTileSub = pomoTileStartBtn = nullptr;

  // Build the page list: Time, Pomodoro, enabled platforms, then the stocks page.
  tileCount = 0;
  if (timeEnabled && tileCount < kMaxHomeTiles) { tileKind[tileCount] = 2; ++tileCount; }
  if (pomodoroEnabled && tileCount < kMaxHomeTiles) { tileKind[tileCount] = 3; ++tileCount; }
  for (int p = 0; p < kNumPlatforms; ++p)
    if (enabled[p] && tileCount < kMaxHomeTiles) {
      tileKind[tileCount] = 0;
      tilePlatform[tileCount] = (Platform)p;
      ++tileCount;
    }
  if (stocksEnabled && tileCount < kMaxHomeTiles) { tileKind[tileCount] = 1; ++tileCount; }
  if (tileCount == 0) { tileKind[0] = 0; tilePlatform[0] = PLATFORM_BILI; tileCount = 1; }
  Serial.printf("[HOME] built %d tiles:", tileCount);
  for (int k = 0; k < tileCount; ++k) Serial.printf(" %d", tileKind[k]);
  Serial.println();

  tileView = lv_tileview_create(scrHome);
  lv_obj_set_size(tileView, kScreenW, kScreenH);
  lv_obj_set_style_bg_opa(tileView, LV_OPA_TRANSP, 0);
  for (int k = 0; k < tileCount; ++k) {
    if (tileKind[k] == 3) buildPomoTile(k);
    else if (tileKind[k] == 2) buildTimeTile(k);
    else if (tileKind[k] == 1) buildStockTile(k);
    else buildTile(k, tilePlatform[k]);
  }

  int initIdx = 0;
  for (int k = 0; k < tileCount; ++k) {
    if (currentIsTime && tileKind[k] == 2) { initIdx = k; break; }
    if (currentIsPomo && tileKind[k] == 3) { initIdx = k; break; }
    if (currentIsStocks && tileKind[k] == 1) { initIdx = k; break; }
    if (!currentIsTime && !currentIsPomo && !currentIsStocks && tileKind[k] == 0 &&
        tilePlatform[k] == currentPlatform) { initIdx = k; break; }
  }
  currentTileIdx = initIdx;
  currentIsTime = currentIsStocks = currentIsPomo = false;
  if (tileKind[initIdx] == 3) currentIsPomo = true;
  else if (tileKind[initIdx] == 2) currentIsTime = true;
  else if (tileKind[initIdx] == 1) currentIsStocks = true;
  else currentPlatform = tilePlatform[initIdx];
  // Set the initial tile BEFORE wiring the change callback.
  lv_obj_set_tile_id(tileView, initIdx, 0, LV_ANIM_OFF);
  lv_obj_add_event_cb(tileView, tileChangedCb, LV_EVENT_VALUE_CHANGED, NULL);

  // settings gear (fixed, on top of the tileview). No shadow: these corner buttons
  // sit inside the tileview's redraw region, so a blurred shadow would be re-rendered
  // every swipe frame for no visible benefit.
  lv_obj_t *gear = lv_btn_create(scrHome);
  lv_obj_set_size(gear, 40, 32);
  lv_obj_align(gear, LV_ALIGN_TOP_RIGHT, -4, 8);
  lv_obj_set_style_shadow_width(gear, 0, 0);
  lv_obj_add_event_cb(gear, gearClickedCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *gl = lv_label_create(gear);
  lv_label_set_text(gl, LV_SYMBOL_SETTINGS);
  lv_obj_center(gl);

  // pen icon left of the gear: edit the current page's settings directly
  lv_obj_t *edit = lv_btn_create(scrHome);
  lv_obj_set_size(edit, 40, 32);
  lv_obj_align_to(edit, gear, LV_ALIGN_OUT_LEFT_MID, -6, 0);
  lv_obj_set_style_shadow_width(edit, 0, 0);
  lv_obj_add_event_cb(edit, editCurrentCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *el = lv_label_create(edit);
  lv_label_set_text(el, LV_SYMBOL_EDIT);
  lv_obj_center(el);

  uiReady = true;
  for (int k = 0; k < tileCount; ++k)
    if (tileKind[k] == 0) refreshPlatformLabels(tilePlatform[k]);
  if (stocksEnabled) updateStockTile();
}

// ---------------------------------------------------------------------------
// Settings list
// ---------------------------------------------------------------------------
void openManage();
void openDeveloper();
void openAbout();

void settingsItemCb(lv_event_t *e) {
  int idx = (int)(intptr_t)lv_event_get_user_data(e);
  switch (idx) {
    case 0: openWifi(); break;
    case 1: openWebConfig(); break;
    case 2: openManage(); break;
    case 3: openRefreshSettings(); break;
    case 4: openSlideshow(); break;
    case 5: openThemeSettings(); break;
    case 6: openDeveloper(); break;
    case 7: openAbout(); break;
    case 8: openReset(); break;
  }
}

void openSettings() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("设置", "Settings"));

  lv_obj_t *list = lv_list_create(scr);
  lv_obj_set_size(list, kScreenW - 16, kScreenH - 48);
  lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 44);

  const char *items[] = {"Wi-Fi",      "Setup with other devices", "Manage",
                         "Refresh Settings", "Slideshow", "Theme", "Developer",
                         "About", "Reset"};
  const char *icons[] = {LV_SYMBOL_WIFI,    LV_SYMBOL_DRIVE,    LV_SYMBOL_LIST,
                         LV_SYMBOL_REFRESH, LV_SYMBOL_IMAGE,    LV_SYMBOL_EYE_OPEN,
                         LV_SYMBOL_SETTINGS, LV_SYMBOL_HOME, LV_SYMBOL_TRASH};
  for (int i = 0; i < 9; ++i) {
    lv_obj_t *btn = lv_list_add_btn(list, icons[i], items[i]);
    lv_obj_add_event_cb(btn, settingsItemCb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
  }
  pushPage(scr);
}

void openAbout() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, "About");

  lv_obj_t *title = lv_label_create(scr);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
  lv_label_set_text(title, "Final Dash ESP32");
  lv_obj_align(title, LV_ALIGN_CENTER, 0, -32);

  lv_obj_t *author = lv_label_create(scr);
  lv_obj_set_style_text_font(author, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(author, lv_color_hex(accentColor), 0);
  lv_label_set_text(author, "by Louie");
  lv_obj_align(author, LV_ALIGN_CENTER, 0, 12);

  lv_obj_t *detail = lv_label_create(scr);
  lv_obj_set_style_text_font(detail, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(detail, lv_color_hex(0x888888), 0);
  lv_label_set_text(detail, "Powered by LVGL 8.4.0");
  lv_obj_align(detail, LV_ALIGN_CENTER, 0, 48);

  lv_obj_t *github = lv_label_create(scr);
  lv_obj_set_width(github, kScreenW - 16);
  lv_label_set_long_mode(github, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_font(github, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_align(github, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(github, lv_color_hex(0x4C9AFF), 0);
  lv_label_set_text(github, "https://github.com/MrTangLuyao/\nFinal-Dash-ESP32");
  lv_obj_align(github, LV_ALIGN_CENTER, 0, 83);

  pushPage(scr);
}

// ---------------------------------------------------------------------------
// Manage: merged Account + Platforms (2-level menu). A source's page lets you
// toggle "show on home" and edit its account.
// ---------------------------------------------------------------------------
lv_obj_t *srcCfgAcctLabel = nullptr;
Platform srcCfgP = PLATFORM_BILI;

void srcShowSwCb(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  Platform p = (Platform)(intptr_t)lv_event_get_user_data(e);
  bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
  if (!on) {  // keep at least one shown
    bool other = timeEnabled || pomodoroEnabled || stocksEnabled;
    for (int i = 0; i < kNumPlatforms; ++i)
      if (i != p && enabled[i]) other = true;
    if (!other) { lv_obj_add_state(sw, LV_STATE_CHECKED); return; }
  }
  enabled[p] = on;
  saveSettings();
  homeNeedsRebuild = true;
}

void srcAcctEditCb(lv_event_t *e) {
  Platform p = (Platform)(intptr_t)lv_event_get_user_data(e);
  const char *title =
      p == PLATFORM_BILI ? "Bilibili UID" : "YouTube channel ID (UC...)";
  lv_keyboard_mode_t mode =
      p == PLATFORM_BILI ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER;
  openTextInput(title, pdata[p].account, mode, INPUT_ACCOUNT, p);
}

void openSourceConfig(Platform p) {
  srcCfgP = p;
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, platformName(p));

  // "Show on home" switch row
  lv_obj_t *row = lv_obj_create(scr);
  lv_obj_set_size(row, kScreenW - 16, 48);
  lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 52);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *rl = lv_label_create(row);
  lv_label_set_text(rl, "Show on home");
  lv_obj_align(rl, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t *sw = lv_switch_create(row);
  lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
  if (enabled[p]) lv_obj_add_state(sw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sw, srcShowSwCb, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)p);

  // Account edit button (shows current value)
  lv_obj_t *btn = lv_btn_create(scr);
  lv_obj_set_size(btn, kScreenW - 16, 56);
  lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 112);
  lv_obj_add_event_cb(btn, srcAcctEditCb, LV_EVENT_CLICKED, (void *)(intptr_t)p);
  lv_obj_t *cap = lv_label_create(btn);
  lv_label_set_text(cap, "Account");
  lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 4, 2);
  srcCfgAcctLabel = lv_label_create(btn);
  lv_label_set_long_mode(srcCfgAcctLabel, LV_LABEL_LONG_DOT);
  lv_obj_set_width(srcCfgAcctLabel, kScreenW - 40);
  lv_label_set_text(srcCfgAcctLabel,
                    pdata[p].account.length() ? pdata[p].account.c_str() : "(tap to set)");
  lv_obj_align(srcCfgAcctLabel, LV_ALIGN_BOTTOM_LEFT, 4, -2);
  pushPage(scr);
}

constexpr int kManageStocks = 100;
constexpr int kManageTime = 101;
constexpr int kManagePomo = 102;

void stocksShowSwCb(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
  if (!on) {
    bool other = timeEnabled || pomodoroEnabled;
    for (int i = 0; i < kNumPlatforms; ++i) if (enabled[i]) other = true;
    if (!other) { lv_obj_add_state(sw, LV_STATE_CHECKED); return; }
  }
  stocksEnabled = on;
  saveSettings();
  homeNeedsRebuild = true;
}

void stocksCodesEditCb(lv_event_t *e) {
  openTextInput("Stock codes (comma)", stockCodes, LV_KEYBOARD_MODE_TEXT_LOWER, INPUT_STOCKS,
                PLATFORM_BILI);
}

void stocksColorSwCb(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  stockRedUp = lv_obj_has_state(sw, LV_STATE_CHECKED);
  saveSettings();
  updateStockTile();
}

void openStocksConfig() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, "Stocks");

  lv_obj_t *row = lv_obj_create(scr);
  lv_obj_set_size(row, kScreenW - 16, 48);
  lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 50);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *rl = lv_label_create(row);
  lv_label_set_text(rl, "Show on home");
  lv_obj_align(rl, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t *sw = lv_switch_create(row);
  lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
  if (stocksEnabled) lv_obj_add_state(sw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sw, stocksShowSwCb, LV_EVENT_VALUE_CHANGED, NULL);

  // Color direction: ON = red up / green down; OFF = green up / red down (default)
  lv_obj_t *crow = lv_obj_create(scr);
  lv_obj_set_size(crow, kScreenW - 16, 48);
  lv_obj_align(crow, LV_ALIGN_TOP_MID, 0, 106);
  lv_obj_clear_flag(crow, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *cl = lv_label_create(crow);
  lv_label_set_text(cl, "Red = up");
  lv_obj_align(cl, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t *csw = lv_switch_create(crow);
  lv_obj_align(csw, LV_ALIGN_RIGHT_MID, 0, 0);
  if (stockRedUp) lv_obj_add_state(csw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(csw, stocksColorSwCb, LV_EVENT_VALUE_CHANGED, NULL);

  lv_obj_t *btn = lv_btn_create(scr);
  lv_obj_set_size(btn, kScreenW - 16, 56);
  lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 164);
  lv_obj_add_event_cb(btn, stocksCodesEditCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *cap = lv_label_create(btn);
  lv_label_set_text(cap, "Codes");
  lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 4, 2);
  srcCfgAcctLabel = lv_label_create(btn);  // reuse: updated by INPUT_STOCKS too
  lv_label_set_long_mode(srcCfgAcctLabel, LV_LABEL_LONG_DOT);
  lv_obj_set_width(srcCfgAcctLabel, kScreenW - 40);
  lv_label_set_text(srcCfgAcctLabel, stockCodes.length() ? stockCodes.c_str() : "(tap to set)");
  lv_obj_align(srcCfgAcctLabel, LV_ALIGN_BOTTOM_LEFT, 4, -2);

  lv_obj_t *hint = lv_label_create(scr);
  lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(hint, kScreenW - 24);
  lv_obj_set_style_text_color(hint, lv_color_hex(0x999999), 0);
  lv_label_set_text(hint, "e.g. sh000001, usAAPL, hk00700, 600519");
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
  pushPage(scr);
}

// ---- Time / clock config -------------------------------------------------
lv_obj_t *tzCfgLabel = nullptr;  // "UTC+8:00" on the timezone row

void tzLabelRefresh() {
  if (!tzCfgLabel) return;
  int am = tzOffsetMin < 0 ? -tzOffsetMin : tzOffsetMin;
  char b[20];
  snprintf(b, sizeof(b), "UTC%c%d:%02d", tzOffsetMin < 0 ? '-' : '+', am / 60, am % 60);
  lv_label_set_text(tzCfgLabel, b);
}

void tzMinusCb(lv_event_t *e) {
  if (tzOffsetMin > -720) tzOffsetMin -= 30;  // 30-min steps, down to UTC-12
  tzLabelRefresh();
  saveSettings();
  applyTimeConfig();
  updateTimeTile();
}
void tzPlusCb(lv_event_t *e) {
  if (tzOffsetMin < 840) tzOffsetMin += 30;  // up to UTC+14
  tzLabelRefresh();
  saveSettings();
  applyTimeConfig();
  updateTimeTile();
}

void ntpEditCb(lv_event_t *e) {
  openTextInput("NTP server", ntpServer, LV_KEYBOARD_MODE_TEXT_LOWER, INPUT_NTP, PLATFORM_BILI);
}

void syncNowCb(lv_event_t *e) {
  applyTimeConfig();
  updateTimeTile();
}

// Manual time-of-day + date pickers (used when there's no network).
lv_obj_t *rollY, *rollMo, *rollD, *rollH, *rollMi;

static lv_obj_t *makeRoller(lv_obj_t *parent, const char *opts, int sel, int x, int w) {
  lv_obj_t *r = lv_roller_create(parent);
  lv_roller_set_options(r, opts, LV_ROLLER_MODE_NORMAL);
  lv_roller_set_visible_row_count(r, 3);
  lv_obj_set_width(r, w);
  lv_obj_align(r, LV_ALIGN_CENTER, x, 6);
  if (sel >= 0) lv_roller_set_selected(r, sel, LV_ANIM_OFF);
  return r;
}

void timeManualApplyCb(lv_event_t *e) {
  struct tm tm = {};
  tm.tm_year = (2024 + (int)lv_roller_get_selected(rollY)) - 1900;
  tm.tm_mon = (int)lv_roller_get_selected(rollMo);
  tm.tm_mday = (int)lv_roller_get_selected(rollD) + 1;
  tm.tm_hour = (int)lv_roller_get_selected(rollH);
  tm.tm_min = (int)lv_roller_get_selected(rollMi);
  tm.tm_sec = 0;
  tm.tm_isdst = 0;
  time_t t = mktime(&tm);  // interpreted in the configured local TZ
  struct timeval tv;
  tv.tv_sec = t;
  tv.tv_usec = 0;
  settimeofday(&tv, nullptr);
  updateTimeTile();
  popPage();
}

void openTimeManual() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, "Set time");

  // Seed the rollers from the current local time (or a sane default).
  time_t now = time(nullptr);
  struct tm ti;
  localtime_r(&now, &ti);
  if (now < 1700000000) { ti.tm_year = 2026 - 1900; ti.tm_mon = 0; ti.tm_mday = 1; ti.tm_hour = 12; ti.tm_min = 0; }

  String yrs, mds, hrs, mis;
  static const char *moOpts =
      "Jan\nFeb\nMar\nApr\nMay\nJun\nJul\nAug\nSep\nOct\nNov\nDec";
  for (int y = 2024; y <= 2035; ++y) { yrs += String(y); if (y < 2035) yrs += "\n"; }
  for (int d = 1; d <= 31; ++d) { char b[4]; snprintf(b, sizeof(b), "%02d", d); mds += b; if (d < 31) mds += "\n"; }
  for (int h = 0; h <= 23; ++h) { char b[4]; snprintf(b, sizeof(b), "%02d", h); hrs += b; if (h < 23) hrs += "\n"; }
  for (int m = 0; m <= 59; ++m) { char b[4]; snprintf(b, sizeof(b), "%02d", m); mis += b; if (m < 59) mis += "\n"; }

  int yi = ti.tm_year + 1900 - 2024; if (yi < 0) yi = 0; if (yi > 11) yi = 11;
  rollY = makeRoller(scr, yrs.c_str(), yi, -128, 64);
  rollMo = makeRoller(scr, moOpts, ti.tm_mon, -64, 56);
  rollD = makeRoller(scr, mds.c_str(), ti.tm_mday - 1, -8, 46);
  rollH = makeRoller(scr, hrs.c_str(), ti.tm_hour, 56, 46);
  rollMi = makeRoller(scr, mis.c_str(), ti.tm_min, 108, 46);

  lv_obj_t *ok = lv_btn_create(scr);
  lv_obj_set_size(ok, 80, 40);
  lv_obj_align(ok, LV_ALIGN_BOTTOM_RIGHT, -8, -6);
  lv_obj_add_event_cb(ok, timeManualApplyCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *ol = lv_label_create(ok);
  lv_label_set_text(ol, "Apply");
  lv_obj_center(ol);
  pushPage(scr);
}

void timeManualCb(lv_event_t *e) { openTimeManual(); }

void timeAutoSwCb(lv_event_t *e) {
  timeAuto = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  saveSettings();
  applyTimeConfig();
  lastNtpMs = millis();
  if (timeNtpRow) {
    if (timeAuto) lv_obj_clear_flag(timeNtpRow, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(timeNtpRow, LV_OBJ_FLAG_HIDDEN);
  }
  if (timeManualBtn) {
    if (timeAuto) lv_obj_add_flag(timeManualBtn, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(timeManualBtn, LV_OBJ_FLAG_HIDDEN);
  }
  updateTimeTile();
}
void showSecSwCb(lv_event_t *e) {
  timeShowSec = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  saveSettings();
  updateTimeTile();
}
void showDateSwCb(lv_event_t *e) {
  timeShowDate = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  saveSettings();
  updateTimeTile();
}

// One full-width setting row (label left) as a flex child; returns the row so
// the caller can drop a switch / buttons on the right.
static lv_obj_t *timeSettingRow(lv_obj_t *box, const char *text, int h) {
  lv_obj_t *row = lv_obj_create(box);
  lv_obj_set_size(row, kScreenW - 28, h);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  if (text) {
    lv_obj_t *l = lv_label_create(row);
    lv_label_set_text(l, text);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
  }
  return row;
}

static void timeAddSwitch(lv_obj_t *row, bool on, lv_event_cb_t cb) {
  lv_obj_t *sw = lv_switch_create(row);
  lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
  if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
}

void openTimeConfig() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, "Time");

  lv_obj_t *box = lv_obj_create(scr);
  lv_obj_set_size(box, kScreenW, kScreenH - 44);
  lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 44);
  lv_obj_set_style_border_width(box, 0, 0);
  lv_obj_set_style_pad_all(box, 6, 0);
  lv_obj_set_style_pad_row(box, 6, 0);
  lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  // Set time automatically
  lv_obj_t *arow = timeSettingRow(box, "Set time automatically", 48);
  timeAddSwitch(arow, timeAuto, timeAutoSwCb);

  // Timezone (below the automatic switch)
  lv_obj_t *row = timeSettingRow(box, "Timezone", 48);
  lv_obj_t *plus = lv_btn_create(row);
  lv_obj_set_size(plus, 38, 38);
  lv_obj_align(plus, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_add_event_cb(plus, tzPlusCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *pl = lv_label_create(plus);
  lv_label_set_text(pl, LV_SYMBOL_PLUS);
  lv_obj_center(pl);
  tzCfgLabel = lv_label_create(row);
  lv_obj_align(tzCfgLabel, LV_ALIGN_RIGHT_MID, -48, 0);
  tzLabelRefresh();
  lv_obj_t *minus = lv_btn_create(row);
  lv_obj_set_size(minus, 38, 38);
  lv_obj_align(minus, LV_ALIGN_RIGHT_MID, -120, 0);
  lv_obj_add_event_cb(minus, tzMinusCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *ml = lv_label_create(minus);
  lv_label_set_text(ml, LV_SYMBOL_MINUS);
  lv_obj_center(ml);

  // Display toggles
  timeAddSwitch(timeSettingRow(box, "Show seconds", 48), timeShowSec, showSecSwCb);
  timeAddSwitch(timeSettingRow(box, "Show date", 48), timeShowDate, showDateSwCb);

  // NTP server + Sync now (only when automatic)
  timeNtpRow = timeSettingRow(box, nullptr, 56);
  lv_obj_set_style_bg_opa(timeNtpRow, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(timeNtpRow, 0, 0);
  lv_obj_set_style_pad_all(timeNtpRow, 0, 0);
  lv_obj_t *nbtn = lv_btn_create(timeNtpRow);
  lv_obj_set_size(nbtn, kScreenW - 28 - 104, 54);
  lv_obj_align(nbtn, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_add_event_cb(nbtn, ntpEditCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *ncap = lv_label_create(nbtn);
  lv_label_set_text(ncap, "NTP server");
  lv_obj_align(ncap, LV_ALIGN_TOP_LEFT, 4, 2);
  ntpCfgLabel = lv_label_create(nbtn);
  lv_label_set_long_mode(ntpCfgLabel, LV_LABEL_LONG_DOT);
  lv_obj_set_width(ntpCfgLabel, kScreenW - 28 - 104 - 16);
  lv_label_set_text(ntpCfgLabel, ntpServer.c_str());
  lv_obj_align(ntpCfgLabel, LV_ALIGN_BOTTOM_LEFT, 4, -2);
  lv_obj_t *sync = lv_btn_create(timeNtpRow);
  lv_obj_set_size(sync, 96, 54);
  lv_obj_align(sync, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_add_event_cb(sync, syncNowCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *sl = lv_label_create(sync);
  lv_label_set_text(sl, "Sync now");
  lv_obj_center(sl);
  if (!timeAuto) lv_obj_add_flag(timeNtpRow, LV_OBJ_FLAG_HIDDEN);

  // Manual time set (only when automatic is off)
  timeManualBtn = lv_btn_create(box);
  lv_obj_set_size(timeManualBtn, kScreenW - 28, 46);
  lv_obj_add_event_cb(timeManualBtn, timeManualCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *mcap = lv_label_create(timeManualBtn);
  lv_label_set_text(mcap, "Set time manually");
  lv_obj_center(mcap);
  if (timeAuto) lv_obj_add_flag(timeManualBtn, LV_OBJ_FLAG_HIDDEN);

  pushPage(scr);
}

// ---- Pomodoro config ------------------------------------------------------
// A small reusable integer stepper (minutes / count) for the pomodoro settings.
struct PomoStep {
  int *target;
  int minV, maxV, step;
  const char *suffix;
  lv_obj_t *label;
};
PomoStep pomoFocusStep, pomoShortStep, pomoLongStep, pomoSessStep;

void pomoStepUpdate(PomoStep *s) {
  char b[20];
  snprintf(b, sizeof(b), "%d%s", *s->target, s->suffix);
  lv_label_set_text(s->label, b);
}
void pomoStepApply() {
  // While idle, keep the preview countdown in sync with the (new) durations.
  if (!pomoRunning && !pomoFocusMode) {
    pomoPhaseDurationMs = pomoPhaseTotalMs();
    pomoRemainMs = pomoPhaseDurationMs;
  }
  // RAM-only by design: do not write Pomodoro settings to flash.
  updatePomoUI();
}
void pomoStepMinusCb(lv_event_t *e) {
  PomoStep *s = (PomoStep *)lv_event_get_user_data(e);
  *s->target -= s->step;
  if (*s->target < s->minV) *s->target = s->minV;
  pomoStepUpdate(s);
  pomoStepApply();
}
void pomoStepPlusCb(lv_event_t *e) {
  PomoStep *s = (PomoStep *)lv_event_get_user_data(e);
  *s->target += s->step;
  if (*s->target > s->maxV) *s->target = s->maxV;
  pomoStepUpdate(s);
  pomoStepApply();
}
void makePomoStepRow(lv_obj_t *box, const char *label, PomoStep *s) {
  lv_obj_t *row = timeSettingRow(box, label, 34);
  lv_obj_t *plus = lv_btn_create(row);
  lv_obj_set_size(plus, 30, 30);
  lv_obj_align(plus, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_add_event_cb(plus, pomoStepPlusCb, LV_EVENT_CLICKED, s);
  lv_obj_t *pl = lv_label_create(plus);
  lv_label_set_text(pl, LV_SYMBOL_PLUS);
  lv_obj_center(pl);
  s->label = lv_label_create(row);
  lv_obj_align(s->label, LV_ALIGN_RIGHT_MID, -48, 0);
  pomoStepUpdate(s);
  lv_obj_t *minus = lv_btn_create(row);
  lv_obj_set_size(minus, 30, 30);
  lv_obj_align(minus, LV_ALIGN_RIGHT_MID, -120, 0);
  lv_obj_add_event_cb(minus, pomoStepMinusCb, LV_EVENT_CLICKED, s);
  lv_obj_t *ml = lv_label_create(minus);
  lv_label_set_text(ml, LV_SYMBOL_MINUS);
  lv_obj_center(ml);
}

void pomoShowSwCb(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
  if (!on) {
    bool other = timeEnabled || stocksEnabled;
    for (int i = 0; i < kNumPlatforms; ++i) if (enabled[i]) other = true;
    if (!other) { lv_obj_add_state(sw, LV_STATE_CHECKED); return; }
  }
  pomodoroEnabled = on;
  homeNeedsRebuild = true;
}

void openPomodoroConfig() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, "Pomodoro");

  lv_obj_t *box = lv_obj_create(scr);
  lv_obj_set_size(box, kScreenW, kScreenH - 44);
  lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 44);
  lv_obj_set_style_border_width(box, 0, 0);
  lv_obj_set_style_pad_all(box, 4, 0);
  lv_obj_set_style_pad_row(box, 3, 0);
  lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  timeAddSwitch(timeSettingRow(box, "Show on home", 34), pomodoroEnabled, pomoShowSwCb);

  pomoFocusStep = {&pomoFocusMin, 1, 90, 5, " min", nullptr};
  makePomoStepRow(box, "Focus", &pomoFocusStep);
  pomoShortStep = {&pomoShortMin, 1, 30, 1, " min", nullptr};
  makePomoStepRow(box, "Short break", &pomoShortStep);
  pomoLongStep = {&pomoLongMin, 1, 60, 5, " min", nullptr};
  makePomoStepRow(box, "Long break", &pomoLongStep);
  pomoSessStep = {&pomoSessions, 1, 8, 1, "", nullptr};
  makePomoStepRow(box, "Long break every", &pomoSessStep);

  pushPage(scr);
}

void manageItemCb(lv_event_t *e) {
  int idx = (int)(intptr_t)lv_event_get_user_data(e);
  if (idx == kManageTime) openTimeConfig();
  else if (idx == kManagePomo) openPomodoroConfig();
  else if (idx == kManageStocks) openStocksConfig();
  else openSourceConfig((Platform)idx);
}

// Toggle show/hide from the Manage list. Grays the row label when off (but the
// row stays tappable to edit). Refuses to leave zero pages enabled.
void manageSwCb(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  int idx = (int)(intptr_t)lv_event_get_user_data(e);
  bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);

  if (idx == kManageTime) timeEnabled = on;
  else if (idx == kManagePomo) pomodoroEnabled = on;
  else if (idx == kManageStocks) stocksEnabled = on;
  else enabled[idx] = on;

  // Must keep at least one home page enabled.
  bool any = stocksEnabled || timeEnabled || pomodoroEnabled;
  for (int i = 0; i < kNumPlatforms; ++i)
    if (enabled[i]) any = true;
  if (!any) {
    lv_obj_add_state(sw, LV_STATE_CHECKED);
    if (idx == kManageTime) timeEnabled = true;
    else if (idx == kManagePomo) pomodoroEnabled = true;
    else if (idx == kManageStocks) stocksEnabled = true;
    else enabled[idx] = true;
    on = true;
  }

  if (idx != kManagePomo) saveSettings();  // Pomodoro visibility is RAM-only
  homeNeedsRebuild = true;

  lv_obj_t *row = lv_obj_get_parent(sw);
  lv_obj_t *l = lv_obj_get_child(row, 0);
  if (l) {
    if (on) lv_obj_remove_local_style_prop(l, LV_STYLE_TEXT_COLOR, 0);
    else lv_obj_set_style_text_color(l, lv_color_hex(0x777777), 0);
  }
}

// One Manage row (a flex child): tap anywhere opens the config page; the switch
// on the right toggles show/hide. Label is grayed when hidden.
static void makeManageRow(lv_obj_t *parent, const char *name, bool on, int idx) {
  lv_obj_t *row = lv_obj_create(parent);
  lv_obj_set_size(row, kScreenW - 28, 44);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_pad_all(row, 8, 0);
  lv_obj_add_event_cb(row, manageItemCb, LV_EVENT_CLICKED, (void *)(intptr_t)idx);

  lv_obj_t *l = lv_label_create(row);
  lv_label_set_text(l, name);
  lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
  if (!on) lv_obj_set_style_text_color(l, lv_color_hex(0x777777), 0);

  lv_obj_t *sw = lv_switch_create(row);
  lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
  if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sw, manageSwCb, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)idx);
}

void openManage() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, "Manage");

  lv_obj_t *box = lv_obj_create(scr);
  lv_obj_set_size(box, kScreenW, kScreenH - 44);
  lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 44);
  lv_obj_set_style_border_width(box, 0, 0);
  lv_obj_set_style_pad_all(box, 6, 0);
  lv_obj_set_style_pad_row(box, 4, 0);
  lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  makeManageRow(box, "Time", timeEnabled, kManageTime);
  makeManageRow(box, "Pomodoro", pomodoroEnabled, kManagePomo);
  for (int i = 0; i < kNumPlatforms; ++i) {
    if (!platformUsable((Platform)i)) continue;
    makeManageRow(box, platformName((Platform)i), enabled[i], i);
  }
  makeManageRow(box, "Stocks", stocksEnabled, kManageStocks);

  lv_obj_t *note = lv_label_create(box);
  lv_label_set_text(note, "Tap a row to edit  -  switch shows/hides it");
  lv_obj_set_style_text_color(note, lv_color_hex(0x777777), 0);
  pushPage(scr);
}

// ---------------------------------------------------------------------------
// Wi-Fi setup
// ---------------------------------------------------------------------------
void wifiPickCb(lv_event_t *e) {
  lv_obj_t *btn = lv_event_get_target(e);
  const char *ssid = lv_list_get_btn_text(lv_obj_get_parent(btn), btn);
  pendingSsid = String(ssid);
  openTextInput(T("Wi-Fi 密码", "Wi-Fi Password"), "", LV_KEYBOARD_MODE_TEXT_LOWER,
                INPUT_WIFI_PASS, PLATFORM_BILI);
}

// A reusable spinner + caption overlay on the top layer (covers any screen).
lv_obj_t *makeOverlaySpinner(const char *caption) {
  lv_obj_t *ov = lv_obj_create(lv_layer_top());
  lv_obj_set_size(ov, kScreenW, kScreenH);
  lv_obj_center(ov);
  lv_obj_set_style_radius(ov, 0, 0);
  lv_obj_set_style_border_width(ov, 0, 0);
  lv_obj_set_style_bg_color(ov, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(ov, LV_OPA_50, 0);
  lv_obj_clear_flag(ov, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *sp = lv_spinner_create(ov, 900, 60);
  lv_obj_set_size(sp, 52, 52);
  lv_obj_align(sp, LV_ALIGN_CENTER, 0, -10);
  lv_obj_t *l = lv_label_create(ov);
  lv_label_set_text(l, caption);
  lv_obj_align(l, LV_ALIGN_CENTER, 0, 36);
  return ov;
}

void beginWifiScan() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true, true);
  delay(300);
  rgbStartWifiScan();
  WiFi.scanNetworks(true /*async*/);
  wifiOp = WIFI_SCANNING;
  wifiOpStart = millis();
  if (wifiInfo) lv_label_set_text(wifiInfo, "Scanning...");
}

// A scan can finish after the user has already left this page. Clear all UI
// pointers during deletion so finishScan() never deletes stale LVGL objects.
void wifiPageDeleteCb(lv_event_t *e) {
  if (lv_event_get_target(e) != wifiScrRef) return;
  wifiScrRef = nullptr;
  wifiSpinner = nullptr;
  wifiInfo = nullptr;
  rgbStopWifiScan();
  if (wifiOp == WIFI_WAIT_FETCH) wifiOp = WIFI_IDLE;
}

void openWifi() {
  // Discard an abandoned scan before starting a new Wi-Fi page.
  if (wifiOp == WIFI_SCANNING) {
    WiFi.scanDelete();
    rgbStopWifiScan();
    wifiOp = WIFI_IDLE;
  }
  lv_obj_t *scr = makeScreen();
  lv_obj_add_event_cb(scr, wifiPageDeleteCb, LV_EVENT_DELETE, nullptr);
  makeHeader(scr, "Wi-Fi");
  wifiScrRef = scr;

  wifiSpinner = lv_spinner_create(scr, 900, 60);
  lv_obj_set_size(wifiSpinner, 52, 52);
  lv_obj_align(wifiSpinner, LV_ALIGN_CENTER, 0, -10);
  wifiInfo = lv_label_create(scr);
  lv_label_set_text(wifiInfo, g_fetchBusy ? "Waiting for refresh..." : "Scanning...");
  lv_obj_align(wifiInfo, LV_ALIGN_CENTER, 0, 36);
  pushPage(scr);

  // Wi-Fi scans and TLS fetches share the same radio/heap. Wait for an in-flight
  // refresh instead of racing the ESP32 Wi-Fi stack from two cores.
  if (g_fetchBusy) wifiOp = WIFI_WAIT_FETCH;
  else beginWifiScan();
}

// Called from loop() when the async scan finishes; builds the network list.
void finishScan(int n) {
  rgbStopWifiScan();
  bool valid = (lv_scr_act() == wifiScrRef) && wifiScrRef;
  if (wifiSpinner) { lv_obj_del(wifiSpinner); wifiSpinner = nullptr; }
  if (wifiInfo) { lv_obj_del(wifiInfo); wifiInfo = nullptr; }
  std::vector<String> nets;
  for (int i = 0; i < n; ++i) {
    String s = WiFi.SSID(i);
    bool seen = false;
    for (auto &x : nets) if (x == s) seen = true;
    if (!seen && s.length()) nets.push_back(s);
  }
  WiFi.scanDelete();
  if (!valid) { wifiScrRef = nullptr; return; }

  lv_obj_t *list = lv_list_create(wifiScrRef);
  lv_obj_set_size(list, kScreenW - 16, kScreenH - 48);
  lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 44);
  if (nets.empty()) lv_list_add_text(list, "No networks found");
  for (const auto &s : nets) {
    lv_obj_t *btn = lv_list_add_btn(list, LV_SYMBOL_WIFI, s.c_str());
    lv_obj_add_event_cb(btn, wifiPickCb, LV_EVENT_CLICKED, NULL);
  }
}

// Start an async connect (non-blocking); loop() polls WiFi.status().
void startConnect(const String &ssid, const String &pass) {
  connSsid = ssid;
  connPass = pass;
  connOverlay = makeOverlaySpinner("Connecting...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(connSsid.c_str(), connPass.c_str());
  wifiOp = WIFI_CONNECTING;
  wifiOpStart = millis();
}

void onWifiConnected(bool ok) {
  if (connOverlay) { lv_obj_del(connOverlay); connOverlay = nullptr; }
  if (!ok) {  // overlay gone -> back on the network list, user can re-pick
    return;
  }
  connectedSsid = connSsid;
  rememberWifi(connSsid, connPass);
  saveSettings();
  applyTimeConfig();  // network is up: kick an NTP sync
  lastNtpMs = millis();
  if (wizardMode) {
    if (webAfterWifi) openWebConfig();  // wizard: configure from another device
    else wizardGoPlatforms();
    return;
  }
  goHomeClean();
  if (pdata[currentPlatform].account.length() > 0) refreshPlatform(currentPlatform, true);
  lastFetchMs = millis();
}

// ---------------------------------------------------------------------------
// Account setup
// ---------------------------------------------------------------------------
void accountPickCb(lv_event_t *e) {
  Platform p = (Platform)(intptr_t)lv_event_get_user_data(e);
  const char *title = p == PLATFORM_BILI ? T("B站 UID", "Bilibili UID")
                      : p == PLATFORM_DOUYIN ? T("抖音链接", "Douyin link")
                      : p == PLATFORM_XHS ? T("小红书链接", "Rednote link")
                                          : T("YT 频道ID", "YouTube channel ID");
  lv_keyboard_mode_t mode = p == PLATFORM_BILI ? LV_KEYBOARD_MODE_NUMBER
                                               : LV_KEYBOARD_MODE_TEXT_LOWER;
  openTextInput(title, pdata[p].account, mode, INPUT_ACCOUNT, p);
}

void openAccountChoose() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("账号", "Account"));

  int row = 0;
  for (int i = 0; i < kNumPlatforms; ++i) {
    if (!platformUsable((Platform)i)) continue;
    lv_obj_t *btn = lv_btn_create(scr);
    lv_obj_set_size(btn, kScreenW - 40, 44);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 52 + row * 56);
    lv_obj_set_style_bg_color(btn, lv_color_hex(platformColor((Platform)i)), 0);
    lv_obj_add_event_cb(btn, accountPickCb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    lv_obj_t *l = lv_label_create(btn);
    lv_label_set_text(l, platformName((Platform)i));
    lv_obj_center(l);
    ++row;
  }
  lv_obj_t *note = lv_label_create(scr);
  lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(note, kScreenW - 30);
  lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(note, lv_color_hex(0x999999), 0);
  lv_label_set_text(note, "Douyin & Rednote unavailable (platform restrictions)");
  lv_obj_align(note, LV_ALIGN_BOTTOM_MID, 0, -12);
  pushPage(scr);
}

// ---------------------------------------------------------------------------
// Shared text input (textarea + keyboard)
// ---------------------------------------------------------------------------
lv_obj_t *inputTextarea = nullptr;

// The password keyboard closes with a 200 ms screen animation. Starting Wi-Fi
// immediately can finish before that animation does (especially in the desktop
// simulator or with a previously-associated AP), causing the destination page
// to be deleted while LVGL is still animating it. Start only after navigation
// has settled so goHomeClean() always receives a live active screen.
void startWifiAfterKeyboardCb(lv_timer_t *timer) {
  lv_timer_del(timer);
  startConnect(connSsid, connPass);
}

void keyboardEventCb(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  if (code == LV_EVENT_READY) {
    String value = String(lv_textarea_get_text(inputTextarea));
    InputTarget target = inputTarget;
    Platform p = inputPlatform;
    inputTarget = INPUT_NONE;
    if (target == INPUT_WIFI_PASS) {
      connSsid = pendingSsid;
      connPass = value;
      popPage();              // close the keyboard, back to the network list
      lv_timer_create(startWifiAfterKeyboardCb, 260, nullptr);
      return;
    }
    if (target == INPUT_ACCOUNT) {
      pdata[p].account = value;
      pdata[p].hasNum = false;
      pdata[p].fans = "--";
      pdata[p].statusCode = value.length() ? ST_TAPREFRESH : ST_SETACCT;
      pdata[p].ok = false;
      saveSettings();
      refreshPlatformLabels(p);
      if (wizardMode && wizardBtnLabel[p]) {
        String t = String(platformName(p)) + (value.length() ? "  " LV_SYMBOL_OK : "");
        lv_label_set_text(wizardBtnLabel[p], t.c_str());
      }
      if (!wizardMode && srcCfgAcctLabel && srcCfgP == p) {  // Manage source page
        lv_label_set_text(srcCfgAcctLabel, value.length() ? value.c_str() : "(tap to set)");
      }
    }
    if (target == INPUT_STOCKS) {
      stockCodes = value;
      stkN = 0;
      stkStatus = value.length() ? ST_TAPREFRESH : ST_SETACCT;
      saveSettings();
      if (srcCfgAcctLabel)
        lv_label_set_text(srcCfgAcctLabel, value.length() ? value.c_str() : "(tap to set)");
      updateStockTile();
    }
    if (target == INPUT_NTP) {
      ntpServer = value.length() ? value : "pool.ntp.org";
      saveSettings();
      applyTimeConfig();
      if (ntpCfgLabel) lv_label_set_text(ntpCfgLabel, ntpServer.c_str());
    }
    popPage();
  } else if (code == LV_EVENT_CANCEL) {
    inputTarget = INPUT_NONE;
    popPage();
  }
}

void openTextInput(const char *title, const String &initial, lv_keyboard_mode_t mode,
                   InputTarget target, Platform p) {
  inputTarget = target;
  inputPlatform = p;

  lv_obj_t *scr = makeScreen();

  lv_obj_t *t = lv_label_create(scr);
  lv_label_set_text(t, title);
  lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 6);

  lv_obj_t *ta = lv_textarea_create(scr);
  lv_textarea_set_one_line(ta, true);
  lv_textarea_set_text(ta, initial.c_str());
  lv_obj_set_width(ta, kScreenW - 16);
  lv_obj_align(ta, LV_ALIGN_TOP_MID, 0, 28);
  inputTextarea = ta;

  lv_obj_t *kb = lv_keyboard_create(scr);
  lv_keyboard_set_mode(kb, mode);
  lv_keyboard_set_textarea(kb, ta);
  lv_obj_add_event_cb(kb, keyboardEventCb, LV_EVENT_READY, NULL);
  lv_obj_add_event_cb(kb, keyboardEventCb, LV_EVENT_CANCEL, NULL);

  pushPage(scr);
}

// ---------------------------------------------------------------------------
// Refresh / Slideshow / Theme settings
// ---------------------------------------------------------------------------
lv_obj_t *makeSwitchRow(lv_obj_t *scr, int y, const char *text, bool on,
                        lv_event_cb_t cb) {
  lv_obj_t *row = lv_obj_create(scr);
  lv_obj_set_size(row, kScreenW - 16, 48);
  lv_obj_align(row, LV_ALIGN_TOP_MID, 0, y);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *l = lv_label_create(row);
  lv_label_set_text(l, text);
  lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t *sw = lv_switch_create(row);
  lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
  if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
  return sw;
}

// generic integer stepper (label + - / +) bound to a uint32_t seconds value
struct Stepper {
  uint32_t *target;  // milliseconds value
  uint32_t minSec;
  lv_obj_t *label;
  bool minutes = false;  // display/step in minutes instead of seconds
};
Stepper refreshStepper;
Stepper rotateStepper;
Stepper stockStepper;
Stepper ntpSyncStepper;

void stepperUpdate(Stepper &s) {
  char buf[24];
  if (s.minutes)
    snprintf(buf, sizeof(buf), "%lu min", (unsigned long)(*s.target / 60000UL));
  else
    snprintf(buf, sizeof(buf), "%lu s", (unsigned long)(*s.target / 1000UL));
  lv_label_set_text(s.label, buf);
}

void ntpSyncMinusCb(lv_event_t *e) {
  uint32_t v = ntpSyncMs;
  if (v > kMinNtpSyncMs) v -= 5UL * 60UL * 1000UL;  // 5-minute steps
  if (v < kMinNtpSyncMs) v = kMinNtpSyncMs;
  ntpSyncMs = v;
  stepperUpdate(ntpSyncStepper);
  saveSettings();
}
void ntpSyncPlusCb(lv_event_t *e) {
  ntpSyncMs += 5UL * 60UL * 1000UL;
  stepperUpdate(ntpSyncStepper);
  saveSettings();
}

void refreshMinusCb(lv_event_t *e) {
  uint32_t v = refreshMs / 1000UL;
  if (v > 5) v -= 5;
  if (v < 5) v = 5;
  refreshMs = v * 1000UL;
  stepperUpdate(refreshStepper);
  saveSettings();
}
void refreshPlusCb(lv_event_t *e) {
  refreshMs = (refreshMs / 1000UL + 5) * 1000UL;
  stepperUpdate(refreshStepper);
  saveSettings();
}
void rotateMinusCb(lv_event_t *e) {
  uint32_t v = rotateMs / 1000UL;
  if (v > 2) v -= 1;
  if (v < 2) v = 2;
  rotateMs = v * 1000UL;
  stepperUpdate(rotateStepper);
  saveSettings();
}
void rotatePlusCb(lv_event_t *e) {
  rotateMs = (rotateMs / 1000UL + 1) * 1000UL;
  stepperUpdate(rotateStepper);
  saveSettings();
}
void stockMinusCb(lv_event_t *e) {
  uint32_t v = stockRefreshMs / 1000UL;
  if (v > 5) v -= 5;
  if (v < 5) v = 5;
  stockRefreshMs = v * 1000UL;
  stepperUpdate(stockStepper);
  saveSettings();
}
void stockPlusCb(lv_event_t *e) {
  stockRefreshMs = (stockRefreshMs / 1000UL + 5) * 1000UL;
  stepperUpdate(stockStepper);
  saveSettings();
}

lv_obj_t *makeStepperRow(lv_obj_t *scr, int y, const char *text, Stepper &s,
                         lv_event_cb_t minusCb, lv_event_cb_t plusCb) {
  lv_obj_t *row = lv_obj_create(scr);
  lv_obj_set_size(row, kScreenW - 16, 48);
  lv_obj_align(row, LV_ALIGN_TOP_MID, 0, y);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *l = lv_label_create(row);
  lv_label_set_text(l, text);
  lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);

  lv_obj_t *plus = lv_btn_create(row);
  lv_obj_set_size(plus, 38, 38);
  lv_obj_align(plus, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_add_event_cb(plus, plusCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *pl = lv_label_create(plus);
  lv_label_set_text(pl, LV_SYMBOL_PLUS);
  lv_obj_center(pl);

  lv_obj_t *val = lv_label_create(row);
  lv_obj_align(val, LV_ALIGN_RIGHT_MID, -48, 0);
  s.label = val;
  stepperUpdate(s);

  lv_obj_t *minus = lv_btn_create(row);
  lv_obj_set_size(minus, 38, 38);
  lv_obj_align(minus, LV_ALIGN_RIGHT_MID, -96, 0);
  lv_obj_add_event_cb(minus, minusCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *ml = lv_label_create(minus);
  lv_label_set_text(ml, LV_SYMBOL_MINUS);
  lv_obj_center(ml);
  return row;
}

void autoRefreshSwCb(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  autoRefreshOn = lv_obj_has_state(sw, LV_STATE_CHECKED);
  saveSettings();
}

// ---------------------------------------------------------------------------
// Computer setup: a small LAN web page to fill in accounts/settings from a PC
// ---------------------------------------------------------------------------
String htmlEscape(const String &s) {
  String o;
  for (uint32_t i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '"') o += "&quot;";
    else if (c == '\'') o += "&#39;";
    else o += c;
  }
  return o;
}

void webToggle(String &h, const char *name, const char *title, const char *note, bool on) {
  h += "<label class=toggle><span><b>";
  h += title;
  h += "</b><small>";
  h += note;
  h += "</small></span><input type=checkbox name='";
  h += name;
  h += "'";
  if (on) h += " checked";
  h += "><i></i></label>";
}

void webHandleRoot() {
  String h;
  h.reserve(14000);
  h += R"HTML(<!DOCTYPE html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1">
<title>Final Dash ESP32 Settings</title><style>
:root{--brand:#16a5a0;--brand2:#12827f;--nav:#263746;--ink:#233142;--muted:#6f7f8f;--line:#dce5eb;--bg:#eef3f7;--card:#fff}
*{box-sizing:border-box}html{scroll-behavior:smooth}body{margin:0;background:var(--bg);color:var(--ink);font:15px/1.45 -apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif}
.top{height:64px;background:linear-gradient(110deg,var(--brand2),var(--brand));color:#fff;display:flex;align-items:center;padding:0 max(22px,calc((100vw - 1080px)/2));box-shadow:0 2px 10px #18384b38;position:sticky;top:0;z-index:5}.logo{font-size:21px;font-weight:700}.logo span{font-size:13px;font-weight:500;opacity:.8;margin-left:12px}
.layout{max-width:1080px;margin:22px auto;display:grid;grid-template-columns:220px minmax(0,1fr);gap:22px;padding:0 16px}.side{background:var(--nav);border-radius:10px;padding:12px 0;height:max-content;position:sticky;top:86px;box-shadow:0 5px 18px #23314218}.side b{display:block;color:#91a7b8;font-size:11px;letter-spacing:1.3px;padding:8px 18px}.side a{display:block;color:#dce7ef;text-decoration:none;padding:10px 18px;border-left:3px solid transparent}.side a:hover,.side a:focus{background:#344b5d;border-color:var(--brand);color:#fff}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;margin-bottom:18px;box-shadow:0 3px 12px #2637460d;overflow:hidden;scroll-margin-top:82px}.card h2{font-size:18px;margin:0;padding:16px 20px;border-bottom:1px solid var(--line)}.body{padding:18px 20px}.lead{color:var(--muted);margin:0 0 16px}.grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:15px}.field{display:block}.field>span{display:block;font-weight:650;margin-bottom:6px}.field small,.hint{display:block;color:var(--muted);font-weight:400;margin-top:5px}.field input,.field select{width:100%;height:41px;border:1px solid #c8d5de;border-radius:6px;background:#fff;color:var(--ink);padding:8px 10px;font:inherit;outline:none}.field input:focus,.field select:focus{border-color:var(--brand);box-shadow:0 0 0 3px #16a5a020}.field input[type=color]{padding:4px;cursor:pointer}
.toggle{display:flex;align-items:center;justify-content:space-between;gap:16px;padding:12px 0;border-bottom:1px solid #edf1f4;cursor:pointer}.toggle:last-child{border-bottom:0}.toggle span{min-width:0}.toggle b{display:block}.toggle small{display:block;color:var(--muted);font-weight:400;margin-top:2px}.toggle input{display:none}.toggle i{width:44px;height:24px;border-radius:20px;background:#aebac3;position:relative;flex:0 0 auto;transition:.2s}.toggle i:after{content:"";position:absolute;width:18px;height:18px;left:3px;top:3px;background:#fff;border-radius:50%;box-shadow:0 1px 4px #0004;transition:.2s}.toggle input:checked+i{background:var(--brand)}.toggle input:checked+i:after{transform:translateX(20px)}
.notice{background:#edf9f8;border-left:4px solid var(--brand);padding:11px 13px;border-radius:5px;color:#466}.stats{display:grid;grid-template-columns:repeat(3,1fr);gap:10px}.stat{background:#f5f8fa;border-radius:7px;padding:12px}.stat small{display:block;color:var(--muted)}.stat b{display:block;margin-top:3px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}.savebar{position:sticky;bottom:0;background:#fff;border:1px solid var(--line);border-radius:10px;padding:12px 16px;display:flex;justify-content:flex-end;box-shadow:0 -4px 18px #2637461c}.save{border:0;border-radius:6px;background:var(--brand);color:#fff;font-weight:700;font-size:15px;padding:11px 30px;cursor:pointer}.save:hover{background:var(--brand2)}
@media(max-width:720px){.top{height:56px;padding:0 16px}.logo{font-size:18px}.logo span{display:none}.layout{display:block;margin:12px auto;padding:0 10px}.side{position:sticky;top:56px;z-index:4;display:flex;overflow:auto;border-radius:0;margin:0 -10px 12px;padding:0}.side b{display:none}.side a{white-space:nowrap;padding:11px 13px;border-left:0;border-bottom:3px solid transparent}.grid,.stats{grid-template-columns:1fr}.card{scroll-margin-top:108px}.card h2{padding:14px 16px}.body{padding:15px 16px}}
</style></head><body>
<header class=top><div class=logo>Final Dash ESP32 <span>Device administration</span></div></header>
<form method=POST action=/save onsubmit="return checkPages()"><div class=layout>
<nav class=side><b>SETTINGS</b><a href=#overview>Overview</a><a href=#pages>Home pages</a><a href=#sources>Data sources</a><a href=#time>Time</a><a href=#pomodoro>Pomodoro</a><a href=#refresh>Refresh & slideshow</a><a href=#appearance>Appearance</a></nav><main>
<section class=card id=overview><h2>Overview</h2><div class=body><div class=stats>)HTML";
  h += "<div class=stat><small>Wi-Fi</small><b>" + htmlEscape(connectedSsid.length() ? connectedSsid : WiFi.SSID()) + "</b></div>";
  h += "<div class=stat><small>IP address</small><b>" + WiFi.localIP().toString() + "</b></div>";
  h += "<div class=stat><small>Free heap</small><b>" + String(ESP.getFreeHeap() / 1024) + " KB</b></div>";
  h += R"HTML(</div></div></section>
<section class=card id=pages><h2>Home pages</h2><div class=body><p class=lead>Choose which pages appear in the swipeable dashboard. At least one must remain enabled.</p>)HTML";
  webToggle(h, "etime", "Time", "Clock, date and timezone", timeEnabled);
  webToggle(h, "epomo", "Pomodoro", "Focus and break timer", pomodoroEnabled);
  webToggle(h, "e0", "Bilibili", "Follower counter", enabled[PLATFORM_BILI]);
  webToggle(h, "e3", "YouTube", "Subscriber counter", enabled[PLATFORM_YT]);
  webToggle(h, "estk", "Stocks", "Global market watchlist", stocksEnabled);
  h += R"HTML(</div></section>
<section class=card id=sources><h2>Data sources</h2><div class=body><div class=grid>)HTML";
  h += "<label class=field><span>Bilibili UID</span><input type=text name=b value='" + htmlEscape(pdata[PLATFORM_BILI].account) + "' placeholder='e.g. 11783021'><small>Number after space.bilibili.com/</small></label>";
  h += "<label class=field><span>YouTube channel ID</span><input type=text name=y value='" + htmlEscape(pdata[PLATFORM_YT].account) + "' placeholder='UC...'><small>YouTube Studio - Channel - Advanced</small></label>";
  h += "<label class=field style='grid-column:1/-1'><span>Stock codes</span><input type=text name=stk value='" + htmlEscape(stockCodes) + "' placeholder='usAAPL, sh600519, hk00700'><small>Comma separated; US, HK, Shanghai, Shenzhen and indices are supported.</small></label>";
  h += R"HTML(</div>)HTML";
  webToggle(h, "redup", "Red means up", "Off uses green for gains and red for losses", stockRedUp);
  h += R"HTML(<p class=hint>Douyin and Rednote are unavailable because they do not expose a stable exact follower API.</p></div></section>
<section class=card id=time><h2>Time</h2><div class=body>)HTML";
  webToggle(h, "tmauto", "Set time automatically", "Synchronize with the configured NTP server", timeAuto);
  webToggle(h, "tmsec", "Show seconds", "Display HH:MM:SS on the Time page", timeShowSec);
  webToggle(h, "tmdate", "Show date", "Display date and weekday", timeShowDate);
  h += R"HTML(<div class=grid style='margin-top:15px'><label class=field><span>Timezone</span><select name=tz>)HTML";
  for (int off = -720; off <= 840; off += 30) {
    int am = off < 0 ? -off : off;
    char label[20];
    snprintf(label, sizeof(label), "UTC%c%d:%02d", off < 0 ? '-' : '+', am / 60, am % 60);
    h += "<option value='" + String(off) + "'" + String(off == tzOffsetMin ? " selected" : "") + ">" + label + "</option>";
  }
  h += "</select></label><label class=field><span>NTP server</span><input type=text name=ntp value='" + htmlEscape(ntpServer) + "' placeholder='pool.ntp.org'></label>";
  h += "<label class=field><span>NTP sync interval</span><input type=number name=ntpsync min=5 max=1440 value='" + String(ntpSyncMs / 60000UL) + "'><small>Minutes, minimum 5</small></label>";
  char manualValue[20] = "";
  time_t nowTime = time(nullptr);
  struct tm webTm;
  localtime_r(&nowTime, &webTm);
  if (nowTime >= 1700000000) strftime(manualValue, sizeof(manualValue), "%Y-%m-%dT%H:%M", &webTm);
  h += "<label class=field><span>Manual date & time</span><input type=datetime-local name=manual value='" + String(manualValue) + "'><small>Used only when automatic time is off</small></label></div></div></section>";
  h += R"HTML(<section class=card id=pomodoro><h2>Pomodoro</h2><div class=body><div class=notice>Pomodoro preferences are RAM-only to avoid Flash writes. A reboot restores 25 / 5 / 15 minutes and 4 sessions.</div><div class=grid style='margin-top:15px'>)HTML";
  h += "<label class=field><span>Focus</span><input type=number name=pf min=1 max=90 value='" + String(pomoFocusMin) + "'><small>Minutes</small></label>";
  h += "<label class=field><span>Short break</span><input type=number name=ps min=1 max=30 value='" + String(pomoShortMin) + "'><small>Minutes</small></label>";
  h += "<label class=field><span>Long break</span><input type=number name=pl min=1 max=60 value='" + String(pomoLongMin) + "'><small>Minutes</small></label>";
  h += "<label class=field><span>Long break every</span><input type=number name=pn min=1 max=8 value='" + String(pomoSessions) + "'><small>Focus sessions</small></label></div></div></section>";
  h += R"HTML(<section class=card id=refresh><h2>Refresh & slideshow</h2><div class=body>)HTML";
  webToggle(h, "autorefresh", "Automatic refresh", "Fetch new follower and stock data on a schedule", autoRefreshOn);
  webToggle(h, "show", "Automatic slideshow", "Move to the next home page automatically", slideshowOn);
  h += "<div class=grid style='margin-top:15px'><label class=field><span>Followers refresh</span><input type=number name=refresh min=5 max=86400 value='" + String(refreshMs / 1000UL) + "'><small>Seconds</small></label>";
  h += "<label class=field><span>Stocks refresh</span><input type=number name=stkrefresh min=5 max=86400 value='" + String(stockRefreshMs / 1000UL) + "'><small>Seconds</small></label>";
  h += "<label class=field><span>Page duration</span><input type=number name=rotate min=2 max=3600 value='" + String(rotateMs / 1000UL) + "'><small>Seconds per slideshow page</small></label></div></div></section>";
  char accentHex[8];
  snprintf(accentHex, sizeof(accentHex), "#%06lX", (unsigned long)(accentColor & 0xFFFFFF));
  h += R"HTML(<section class=card id=appearance><h2>Appearance</h2><div class=body>)HTML";
  webToggle(h, "dark", "Dark mode", "Use the dark LVGL theme on the device", darkMode);
  webToggle(h, "devperf", "FPS / CPU overlay", "Runtime diagnostic; always off after reboot", devPerf);
  h += "<div class=grid style='margin-top:15px'><label class=field><span>Accent color</span><input type=color name=accent value='" + String(accentHex) + "'><small>Titles, buttons and progress accents</small></label></div></div></section>";
  h += R"HTML(<div class=savebar><button class=save type=submit>Save settings</button></div></main></div></form>
<script>function checkPages(){let n=['etime','epomo','e0','e3','estk'];if(!n.some(x=>document.querySelector('[name='+x+']').checked)){alert('Enable at least one home page.');return false}return true}</script>
</body></html>)HTML";
  webServer.send(200, "text/html; charset=utf-8", h);
}

long webIntArg(const char *name, long fallback, long minV, long maxV) {
  if (!webServer.hasArg(name)) return fallback;
  long v = webServer.arg(name).toInt();
  return v < minV ? minV : (v > maxV ? maxV : v);
}

void webHandleSave() {
  pdata[PLATFORM_BILI].account = webServer.arg("b");
  pdata[PLATFORM_YT].account = webServer.arg("y");
  enabled[PLATFORM_BILI] = webServer.hasArg("e0");
  enabled[PLATFORM_YT] = webServer.hasArg("e3");
  enabled[PLATFORM_DOUYIN] = false;  // removed platforms stay off
  enabled[PLATFORM_XHS] = false;
  timeEnabled = webServer.hasArg("etime");
  pomodoroEnabled = webServer.hasArg("epomo");
  stocksEnabled = webServer.hasArg("estk");

  stockCodes = webServer.arg("stk");
  stockRedUp = webServer.hasArg("redup");
  stkN = 0;
  stkStatus = stockCodes.length() ? ST_TAPREFRESH : ST_SETACCT;

  pomoFocusMin = webIntArg("pf", pomoFocusMin, 1, 90);
  pomoShortMin = webIntArg("ps", pomoShortMin, 1, 30);
  pomoLongMin = webIntArg("pl", pomoLongMin, 1, 60);
  pomoSessions = webIntArg("pn", pomoSessions, 1, 8);
  if (!pomoRunning && !pomoFocusMode) {
    pomoPhaseDurationMs = pomoPhaseTotalMs();
    pomoRemainMs = pomoPhaseDurationMs;
  }

  if (!enabled[PLATFORM_BILI] && !enabled[PLATFORM_YT] && !stocksEnabled &&
      !timeEnabled && !pomodoroEnabled)
    timeEnabled = true;  // server-side safety if JavaScript is bypassed

  autoRefreshOn = webServer.hasArg("autorefresh");
  refreshMs = (uint32_t)webIntArg("refresh", refreshMs / 1000UL, 5, 86400) * 1000UL;
  stockRefreshMs = (uint32_t)webIntArg("stkrefresh", stockRefreshMs / 1000UL, 5, 86400) * 1000UL;
  rotateMs = (uint32_t)webIntArg("rotate", rotateMs / 1000UL, 2, 3600) * 1000UL;
  slideshowOn = webServer.hasArg("show");

  timeAuto = webServer.hasArg("tmauto");
  timeShowSec = webServer.hasArg("tmsec");
  timeShowDate = webServer.hasArg("tmdate");
  tzOffsetMin = webIntArg("tz", tzOffsetMin, -720, 840);
  ntpServer = webServer.arg("ntp");
  ntpServer.trim();
  if (!ntpServer.length()) ntpServer = "pool.ntp.org";
  ntpSyncMs = (uint32_t)webIntArg("ntpsync", ntpSyncMs / 60000UL, 5, 1440) * 60000UL;
  applyTimeConfig();
  lastNtpMs = millis();

  if (!timeAuto && webServer.hasArg("manual")) {
    String m = webServer.arg("manual");
    if (m.length() >= 16) {
      struct tm ti = {};
      ti.tm_year = m.substring(0, 4).toInt() - 1900;
      ti.tm_mon = m.substring(5, 7).toInt() - 1;
      ti.tm_mday = m.substring(8, 10).toInt();
      ti.tm_hour = m.substring(11, 13).toInt();
      ti.tm_min = m.substring(14, 16).toInt();
      ti.tm_isdst = 0;
      time_t manualTime = mktime(&ti);
      if (manualTime > 0) {
        struct timeval tv = {manualTime, 0};
        settimeofday(&tv, nullptr);
      }
    }
  }

  darkMode = webServer.hasArg("dark");
  devPerf = webServer.hasArg("devperf");
  String accent = webServer.arg("accent");
  if (accent.startsWith("#")) accent.remove(0, 1);
  if (accent.length() == 6) accentColor = strtoul(accent.c_str(), nullptr, 16) & 0xFFFFFF;

  for (int i = 0; i < kNumPlatforms; ++i) {
    pdata[i].hasNum = false;
    pdata[i].fans = "--";
    pdata[i].statusCode = pdata[i].account.length() ? ST_TAPREFRESH : ST_SETACCT;
  }
  saveSettings();
  applyTheme();
  updateTimeTile();
  if (perfLabel) {
    if (devPerf) lv_obj_clear_flag(perfLabel, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(perfLabel, LV_OBJ_FLAG_HIDDEN);
  }
  homeNeedsRebuild = true;
  webServer.send(200, "text/html; charset=utf-8",
                 "<!DOCTYPE html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
                 "<body style='margin:0;background:#eef3f7;color:#233142;font-family:system-ui;text-align:center'>"
                 "<div style='background:#169f9b;color:white;padding:20px;font-size:20px;font-weight:700'>Final Dash ESP32</div>"
                 "<main style='max-width:520px;margin:55px auto;background:white;padding:34px;border-radius:12px;box-shadow:0 5px 24px #2342'>"
                 "<div style='font-size:44px;color:#169f9b'>&#10004;</div><h2>Settings saved</h2>"
                 "<p style='color:#6f7f8f'>The device configuration has been updated.</p>"
                 "<a style='display:inline-block;margin-top:14px;padding:11px 24px;border-radius:6px;background:#169f9b;color:white;text-decoration:none' href=/>&larr; Back to settings</a></main></body>");
}

void startWebServer() {
  if (webActive) return;
  webServer.on("/", webHandleRoot);
  webServer.on("/save", HTTP_POST, webHandleSave);
  webServer.begin();
  webActive = true;
}

void stopWebServer() {
  if (!webActive) return;
  webServer.stop();
  webActive = false;
}

void webDoneCb(lv_event_t *e) {
  stopWebServer();
  bool wiz = wizardMode;
  if (wiz) {
    wizardMode = false;
    setupDone = true;
    for (int i = 0; i < kNumPlatforms; ++i)
      if (enabled[i]) { currentPlatform = (Platform)i; break; }
    saveSettings();
  }
  goHomeClean();
  if (pdata[currentPlatform].account.length() > 0)
    refreshPlatform(currentPlatform, true);
  lastFetchMs = millis();
}

void openWebConfig() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("用其它设备设置", "Setup with other devices"));

  if (WiFi.status() != WL_CONNECTED) {
    lv_obj_t *m = lv_label_create(scr);
    lv_label_set_long_mode(m, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(m, kScreenW - 40);
    lv_obj_set_style_text_align(m, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(m, T("请先连接 Wi-Fi", "Connect Wi-Fi first"));
    lv_obj_align(m, LV_ALIGN_CENTER, 0, 0);
    pushPage(scr);
    return;
  }

  startWebServer();
  String url = "http://" + WiFi.localIP().toString();

  lv_obj_t *tip = lv_label_create(scr);
  lv_label_set_long_mode(tip, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(tip, kScreenW - 30);
  lv_obj_set_style_text_align(tip, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(tip, T("同一 Wi-Fi 下，电脑/手机浏览器打开：",
                           "On the same Wi-Fi, open in a browser:"));
  lv_obj_align(tip, LV_ALIGN_TOP_MID, 0, 52);

  lv_obj_t *u = lv_label_create(scr);
  lv_obj_set_style_text_font(u, &lv_font_montserrat_28, 0);
  lv_obj_set_style_text_color(u, lv_color_hex(accentColor), 0);
  lv_label_set_text(u, url.c_str());
  lv_obj_align(u, LV_ALIGN_CENTER, 0, 6);

  lv_obj_t *done = lv_btn_create(scr);
  lv_obj_set_size(done, kScreenW - 80, 44);
  lv_obj_align(done, LV_ALIGN_BOTTOM_MID, 0, -10);
  lv_obj_add_event_cb(done, webDoneCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *dl = lv_label_create(done);
  lv_label_set_text(dl, T("完成", "Done"));
  lv_obj_center(dl);
  pushPage(scr);
}

void openRefreshSettings() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("刷新设置", "Refresh Settings"));
  makeSwitchRow(scr, 44, T("自动刷新", "Auto refresh"), autoRefreshOn, autoRefreshSwCb);
  refreshStepper.target = &refreshMs;
  refreshStepper.minSec = 5;
  makeStepperRow(scr, 93, "Followers", refreshStepper, refreshMinusCb, refreshPlusCb);
  stockStepper.target = &stockRefreshMs;
  stockStepper.minSec = 5;
  makeStepperRow(scr, 142, "Stocks", stockStepper, stockMinusCb, stockPlusCb);
  ntpSyncStepper.target = &ntpSyncMs;
  ntpSyncStepper.minutes = true;
  makeStepperRow(scr, 191, "Time sync", ntpSyncStepper, ntpSyncMinusCb, ntpSyncPlusCb);
  pushPage(scr);
}

void devPerfSwCb(lv_event_t *e) {
  devPerf = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  // not persisted on purpose (runtime-only diagnostic)
  if (perfLabel) {
    if (devPerf) lv_obj_clear_flag(perfLabel, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(perfLabel, LV_OBJ_FLAG_HIDDEN);
  }
  perfFrames = 0; perfBusyMs = 0; perfWinStart = millis();
}

void openScreenTest() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, "Screen Test");

  struct TestColor { const char *name; uint32_t color; bool darkText; };
  static const TestColor colors[] = {
      {"RED", 0xFF0000, false}, {"GREEN", 0x00FF00, true},
      {"BLUE", 0x0000FF, false}, {"CYAN", 0x00FFFF, true},
      {"MAGENTA", 0xFF00FF, false}, {"YELLOW", 0xFFFF00, true},
      {"WHITE", 0xFFFFFF, true}, {"BLACK", 0x000000, false}};

  for (int i = 0; i < 8; ++i) {
    int col = i % 4;
    int row = i / 4;
    lv_obj_t *block = lv_obj_create(scr);
    lv_obj_remove_style_all(block);
    lv_obj_set_pos(block, 2 + col * 79, 46 + row * 96);
    lv_obj_set_size(block, 77, 92);
    lv_obj_set_style_bg_opa(block, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(block, lv_color_hex(colors[i].color), 0);
    if (i == 7) {
      lv_obj_set_style_border_width(block, 1, 0);
      lv_obj_set_style_border_color(block, lv_color_hex(0x555555), 0);
    }
    lv_obj_t *label = lv_label_create(block);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label,
                                lv_color_hex(colors[i].darkText ? 0x000000 : 0xFFFFFF), 0);
    lv_label_set_text(label, colors[i].name);
    lv_obj_center(label);
  }
  pushPage(scr);
}

constexpr int kTouchTrailDots = 48;
lv_obj_t *touchTrail[kTouchTrailDots] = {};
lv_obj_t *touchCoordLabel = nullptr;
int touchTrailNext = 0;

void touchTestPageDeleteCb(lv_event_t *e) {
  touchCoordLabel = nullptr;
  touchTrailNext = 0;
  for (int i = 0; i < kTouchTrailDots; ++i) touchTrail[i] = nullptr;
}

void touchTestEventCb(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) return;
  lv_indev_t *indev = lv_indev_get_act();
  if (!indev) return;
  lv_point_t point;
  lv_indev_get_point(indev, &point);

  if (touchCoordLabel) {
    char value[32];
    snprintf(value, sizeof(value), "X %d   Y %d", (int)point.x, (int)point.y);
    lv_label_set_text(touchCoordLabel, value);
  }

  lv_obj_t *pad = lv_event_get_target(e);
  lv_obj_t *dot = touchTrail[touchTrailNext];
  if (dot) {
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(dot, point.x - lv_obj_get_x(pad) - 3,
                   point.y - lv_obj_get_y(pad) - 3);
    lv_obj_move_foreground(dot);
  }
  touchTrailNext = (touchTrailNext + 1) % kTouchTrailDots;
}

void makeTouchTarget(lv_obj_t *pad, int x, int y) {
  lv_obj_t *target = lv_obj_create(pad);
  lv_obj_remove_style_all(target);
  lv_obj_set_size(target, 18, 18);
  lv_obj_set_pos(target, x - 9, y - 9);
  lv_obj_set_style_radius(target, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(target, 2, 0);
  lv_obj_set_style_border_color(target, lv_color_hex(0xFF3B30), 0);
}

void openTouchTest() {
  lv_obj_t *scr = makeScreen();
  lv_obj_add_event_cb(scr, touchTestPageDeleteCb, LV_EVENT_DELETE, nullptr);
  makeHeader(scr, "Touch Screen Test");

  touchCoordLabel = lv_label_create(scr);
  lv_obj_set_style_text_color(touchCoordLabel, lv_color_hex(0x999999), 0);
  lv_label_set_text(touchCoordLabel, "Drag through all five targets");
  lv_obj_align(touchCoordLabel, LV_ALIGN_TOP_MID, 0, 47);

  lv_obj_t *pad = lv_obj_create(scr);
  lv_obj_remove_style_all(pad);
  lv_obj_set_pos(pad, 0, 68);
  lv_obj_set_size(pad, kScreenW, kScreenH - 68);
  lv_obj_set_style_bg_opa(pad, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(pad, lv_color_hex(0x171B20), 0);
  lv_obj_add_flag(pad, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(pad, touchTestEventCb, LV_EVENT_ALL, nullptr);

  makeTouchTarget(pad, 14, 14);
  makeTouchTarget(pad, kScreenW - 14, 14);
  makeTouchTarget(pad, 14, kScreenH - 68 - 14);
  makeTouchTarget(pad, kScreenW - 14, kScreenH - 68 - 14);
  makeTouchTarget(pad, kScreenW / 2, (kScreenH - 68) / 2);

  touchTrailNext = 0;
  for (int i = 0; i < kTouchTrailDots; ++i) {
    touchTrail[i] = lv_obj_create(pad);
    lv_obj_remove_style_all(touchTrail[i]);
    lv_obj_set_size(touchTrail[i], 7, 7);
    lv_obj_set_style_radius(touchTrail[i], LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(touchTrail[i], LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(touchTrail[i], lv_color_hex(accentColor), 0);
    lv_obj_add_flag(touchTrail[i], LV_OBJ_FLAG_HIDDEN);
  }
  pushPage(scr);
}

lv_obj_t *devLedStatus = nullptr;

void devLedTestCb(lv_event_t *e) {
  int effect = (int)(intptr_t)lv_event_get_user_data(e);
  if (effect == 0) {
    rgbStartEffect(RGB_BOOT_GREEN);
    if (devLedStatus) lv_label_set_text(devLedStatus, "Green for 5 seconds");
  } else if (effect == 1) {
    rgbStartEffect(RGB_WIFI_SCAN);
    if (devLedStatus) lv_label_set_text(devLedStatus, "Rotating red / green / blue");
  } else {
    rgbStartEffect(RGB_POMO_ALERT);
    if (devLedStatus) lv_label_set_text(devLedStatus, "White flash until exit");
  }
  serviceRgb();
  updateDevLedPreview();
}

void devLedPageDeleteCb(lv_event_t *e) {
  devLedPreview = nullptr;
  devLedStatus = nullptr;
  rgbOff();
}

void makeDevTestButton(lv_obj_t *scr, int y, const char *text, uint32_t color, int effect) {
  lv_obj_t *btn = lv_btn_create(scr);
  lv_obj_set_size(btn, kScreenW - 36, 38);
  lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, y);
  lv_obj_set_style_bg_color(btn, lv_color_hex(color), 0);
  lv_obj_set_style_shadow_width(btn, 0, 0);
  lv_obj_add_event_cb(btn, devLedTestCb, LV_EVENT_CLICKED, (void *)(intptr_t)effect);
  lv_obj_t *label = lv_label_create(btn);
  lv_label_set_text(label, text);
  lv_obj_center(label);
}

void openLedTest() {
  rgbOff();
  lv_obj_t *scr = makeScreen();
  lv_obj_add_event_cb(scr, devLedPageDeleteCb, LV_EVENT_DELETE, nullptr);
  makeHeader(scr, "LED Test");

  devLedPreview = lv_obj_create(scr);
  lv_obj_remove_style_all(devLedPreview);
  lv_obj_set_size(devLedPreview, 22, 22);
  lv_obj_set_style_radius(devLedPreview, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(devLedPreview, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(devLedPreview, lv_color_hex(0x30343A), 0);
  lv_obj_set_style_border_width(devLedPreview, 2, 0);
  lv_obj_set_style_border_color(devLedPreview, lv_color_hex(0x777777), 0);
  lv_obj_align(devLedPreview, LV_ALIGN_TOP_LEFT, 22, 52);

  devLedStatus = lv_label_create(scr);
  lv_obj_set_style_text_color(devLedStatus, lv_color_hex(0x999999), 0);
  lv_label_set_text(devLedStatus, "Back LED is off");
  lv_obj_align(devLedStatus, LV_ALIGN_TOP_LEFT, 56, 55);

  makeDevTestButton(scr, 82, "Boot: green 5 seconds", 0x237A3B, 0);
  makeDevTestButton(scr, 128, "Network: RGB rotate", 0x285C9E, 1);
  makeDevTestButton(scr, 174, "Timer: white flash", 0x9E3838, 2);
  pushPage(scr);
}

void developerToolCb(lv_event_t *e) {
  int tool = (int)(intptr_t)lv_event_get_user_data(e);
  if (tool == 0) openScreenTest();
  else if (tool == 1) openTouchTest();
  else openLedTest();
}

void makeDeveloperToolButton(lv_obj_t *scr, int y, const char *icon, const char *text, int tool) {
  lv_obj_t *btn = lv_btn_create(scr);
  lv_obj_set_size(btn, kScreenW - 32, 36);
  lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, y);
  lv_obj_set_style_shadow_width(btn, 0, 0);
  lv_obj_add_event_cb(btn, developerToolCb, LV_EVENT_CLICKED, (void *)(intptr_t)tool);
  lv_obj_t *label = lv_label_create(btn);
  String caption = String(icon) + "  " + text;
  lv_label_set_text(label, caption.c_str());
  lv_obj_center(label);
}

void openDeveloper() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, "Developer");
  makeSwitchRow(scr, 46, "Show FPS / CPU", devPerf, devPerfSwCb);
  makeDeveloperToolButton(scr, 98, LV_SYMBOL_IMAGE, "Screen Test", 0);
  makeDeveloperToolButton(scr, 138, LV_SYMBOL_EDIT, "Touch Screen Test", 1);
  makeDeveloperToolButton(scr, 178, LV_SYMBOL_BELL, "LED Test", 2);
  lv_obj_t *hint = lv_label_create(scr);
  lv_obj_set_style_text_color(hint, lv_color_hex(0x999999), 0);
  lv_label_set_text(hint, "Runtime-only diagnostics");
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);
  pushPage(scr);
}

void slideshowSwCb(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  slideshowOn = lv_obj_has_state(sw, LV_STATE_CHECKED);
  lastRotateMs = millis();
  saveSettings();
}

void openSlideshow() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("轮播", "Slideshow"));
  makeSwitchRow(scr, 52, T("自动轮播", "Auto rotate"), slideshowOn, slideshowSwCb);
  rotateStepper.target = &rotateMs;
  rotateStepper.minSec = 2;
  makeStepperRow(scr, 108, T("秒数", "Seconds"), rotateStepper, rotateMinusCb, rotatePlusCb);
  pushPage(scr);
}

void themeSwCb(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  darkMode = lv_obj_has_state(sw, LV_STATE_CHECKED);
  saveSettings();
  applyTheme();
}

void themeColorCb(lv_event_t *e) { openColorSelect(); }

lv_obj_t *accentSwatch = nullptr;  // swatch on the Theme page (updated live)

void openThemeSettings() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("主题", "Theme"));
  makeSwitchRow(scr, 52, T("深色模式", "Dark mode"), darkMode, themeSwCb);

  lv_obj_t *colorBtn = lv_btn_create(scr);
  lv_obj_set_size(colorBtn, kScreenW - 16, 44);
  lv_obj_align(colorBtn, LV_ALIGN_TOP_MID, 0, 110);
  lv_obj_add_event_cb(colorBtn, themeColorCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *cl = lv_label_create(colorBtn);
  lv_label_set_text(cl, T("强调色", "Accent color"));
  lv_obj_align(cl, LV_ALIGN_LEFT_MID, 4, 0);
  accentSwatch = lv_obj_create(colorBtn);  // small swatch showing current color
  lv_obj_set_size(accentSwatch, 26, 26);
  lv_obj_align(accentSwatch, LV_ALIGN_RIGHT_MID, -4, 0);
  lv_obj_set_style_radius(accentSwatch, 13, 0);
  lv_obj_set_style_border_width(accentSwatch, 0, 0);
  lv_obj_set_style_bg_color(accentSwatch, lv_color_hex(accentColor), 0);
  pushPage(scr);
}

// Accent colour swatches: 3 brand colours first, then muted/low-saturation tones.
const uint32_t kAccentChoices[] = {
    0xFB7299,  // Bilibili pink
    0x1FB6FF,  // Douyin blue
    0xFF2442,  // Rednote red
    0x66BB6A,  // muted green
    0x9575CD,  // muted purple
    0xFFB74D,  // muted amber
    0x4DB6AC,  // muted teal
    0x7986CB,  // muted indigo
    0xA1887F,  // muted taupe
};
const int kAccentCount = sizeof(kAccentChoices) / sizeof(kAccentChoices[0]);

void colorPickCb(lv_event_t *e) {
  accentColor = (uint32_t)(intptr_t)lv_event_get_user_data(e);
  saveSettings();
  applyTheme();
  if (accentSwatch) lv_obj_set_style_bg_color(accentSwatch, lv_color_hex(accentColor), 0);
  popPage();
}

void openColorSelect() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("强调色", "Accent color"));
  // Grid of pure colour swatches (no text). 4 per row.
  const int cols = 4, sw = 60, sh = 44, gx = 12, gy = 50, px = 8, py = 10;
  for (int i = 0; i < kAccentCount; ++i) {
    int r = i / cols, c = i % cols;
    lv_obj_t *btn = lv_btn_create(scr);
    lv_obj_set_size(btn, sw, sh);
    lv_obj_set_pos(btn, gx + c * (sw + px), gy + r * (sh + py));
    lv_obj_set_style_bg_color(btn, lv_color_hex(kAccentChoices[i]), 0);
    lv_obj_set_style_radius(btn, 8, 0);
    // highlight the current selection with a border
    if (kAccentChoices[i] == accentColor) {
      lv_obj_set_style_border_width(btn, 3, 0);
      lv_obj_set_style_border_color(btn, darkMode ? lv_color_white() : lv_color_black(), 0);
    }
    lv_obj_add_event_cb(btn, colorPickCb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)kAccentChoices[i]);
  }
  pushPage(scr);
}

// ---------------------------------------------------------------------------
// Platforms multi-select (which platforms appear on the home screen)
// ---------------------------------------------------------------------------
void platformChkCb(lv_event_t *e) {
  lv_obj_t *cb = lv_event_get_target(e);
  int p = (int)(intptr_t)lv_event_get_user_data(e);
  bool checked = lv_obj_has_state(cb, LV_STATE_CHECKED);
  // keep at least one enabled
  int count = 0;
  for (int i = 0; i < kNumPlatforms; ++i) if (enabled[i]) count++;
  if (!checked && count <= 1) {
    lv_obj_add_state(cb, LV_STATE_CHECKED);  // refuse to clear the last one
    return;
  }
  enabled[p] = checked;
  saveSettings();
  homeNeedsRebuild = true;  // home rebuilt when we navigate back
}

void openPlatformsSelect() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("展示平台", "Platforms"));
  lv_obj_t *hint = lv_label_create(scr);
  lv_label_set_text(hint, T("勾选要展示的平台", "Pick which to show"));
  lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 44);
  int row = 0;
  for (int i = 0; i < kNumPlatforms; ++i) {
    if (!platformUsable((Platform)i)) continue;
    lv_obj_t *cb = lv_checkbox_create(scr);
    lv_checkbox_set_text(cb, platformName((Platform)i));
    lv_obj_align(cb, LV_ALIGN_TOP_LEFT, 20, 72 + row * 38);
    if (enabled[i]) lv_obj_add_state(cb, LV_STATE_CHECKED);
    lv_obj_add_event_cb(cb, platformChkCb, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)i);
    ++row;
  }
  pushPage(scr);
}

// ---------------------------------------------------------------------------
// Reset (factory-clear all settings, then reboot)
// ---------------------------------------------------------------------------
void resetConfirmCb(lv_event_t *e) {
  prefs.begin("lvglv1", false);
  prefs.clear();
  prefs.end();
  delay(120);
  ESP.restart();
}

void openReset() {
  lv_obj_t *scr = makeScreen();
  makeHeader(scr, T("重置", "Reset"));

  lv_obj_t *warn = lv_label_create(scr);
  lv_label_set_text(warn, T("清除全部设置并重启？", "Erase all settings and reboot?"));
  lv_obj_set_style_text_align(warn, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(warn, LV_ALIGN_TOP_MID, 0, 70);

  lv_obj_t *btn = lv_btn_create(scr);
  lv_obj_set_size(btn, kScreenW - 80, 48);
  lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 120);
  lv_obj_set_style_bg_color(btn, lv_color_hex(0xD11A2A), 0);
  lv_obj_add_event_cb(btn, resetConfirmCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *bl = lv_label_create(btn);
  lv_label_set_text(bl, T("确认重置", "Confirm reset"));
  lv_obj_center(bl);
  pushPage(scr);
}

// ---------------------------------------------------------------------------
// First-run wizard: Welcome -> Wi-Fi -> select platforms (>=1) -> set accounts
// ---------------------------------------------------------------------------
void wizardPlatformTapCb(lv_event_t *e) {
  Platform p = (Platform)(intptr_t)lv_event_get_user_data(e);
  const char *title = p == PLATFORM_BILI ? "Bilibili UID"
                      : p == PLATFORM_DOUYIN ? "Douyin link"
                      : p == PLATFORM_XHS ? "Rednote link"
                                          : "YouTube channel ID";
  lv_keyboard_mode_t mode = p == PLATFORM_BILI ? LV_KEYBOARD_MODE_NUMBER
                                               : LV_KEYBOARD_MODE_TEXT_LOWER;
  openTextInput(title, pdata[p].account, mode, INPUT_ACCOUNT, p);
}

// Step 2 done: accounts are optional, so this always finishes the wizard.
void wizardDoneCb(lv_event_t *e) {
  wizardMode = false;
  setupDone = true;
  bool anyPlat = false;
  for (int i = 0; i < kNumPlatforms; ++i)
    if (enabled[i]) { currentPlatform = (Platform)i; anyPlat = true; break; }
  // Home opens on the first page: Time, then Pomodoro, then a platform, then stocks.
  currentIsTime = false;
  currentIsStocks = false;
  currentIsPomo = false;
  if (timeEnabled) currentIsTime = true;
  else if (pomodoroEnabled) currentIsPomo = true;
  else if (!anyPlat && stocksEnabled) currentIsStocks = true;
  saveSettings();
  homeNeedsRebuild = true;  // rebuild home from the enabled set
  goHomeClean();
  if (anyPlat && pdata[currentPlatform].account.length() > 0)
    refreshPlatform(currentPlatform, true);
  lastFetchMs = millis();
}

void wizardTimeTapCb(lv_event_t *e) { openTimeConfig(); }
void wizardPomoTapCb(lv_event_t *e) { openPomodoroConfig(); }
void wizardStocksTapCb(lv_event_t *e) {
  openTextInput("Stock codes (comma)", stockCodes, LV_KEYBOARD_MODE_TEXT_LOWER, INPUT_STOCKS,
                PLATFORM_BILI);
}

lv_obj_t *buildWizardAccounts() {
  lv_obj_t *scr = makeScreen();
  lv_obj_t *t = lv_label_create(scr);
  lv_label_set_text(t, T("设置账号（可跳过）", "Set accounts (optional)"));
  lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 10);

  int y = 44;
  if (timeEnabled) {  // Time settings entry (timezone / NTP / manual)
    lv_obj_t *tb = lv_btn_create(scr);
    lv_obj_set_size(tb, kScreenW - 40, 32);
    lv_obj_align(tb, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_set_style_bg_color(tb, lv_color_hex(accentColor), 0);
    lv_obj_add_event_cb(tb, wizardTimeTapCb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *tl = lv_label_create(tb);
    lv_label_set_text(tl, "Time settings");
    lv_obj_center(tl);
    y += 38;
  }
  if (pomodoroEnabled) {  // Pomodoro durations
    lv_obj_t *pb = lv_btn_create(scr);
    lv_obj_set_size(pb, kScreenW - 40, 32);
    lv_obj_align(pb, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_set_style_bg_color(pb, lv_color_hex(kPomoFocusColor), 0);
    lv_obj_add_event_cb(pb, wizardPomoTapCb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *plb = lv_label_create(pb);
    lv_label_set_text(plb, "Pomodoro settings");
    lv_obj_center(plb);
    y += 38;
  }
  for (int i = 0; i < kNumPlatforms; ++i) {
    wizardBtnLabel[i] = nullptr;
    if (!enabled[i]) continue;
    lv_obj_t *btn = lv_btn_create(scr);
    lv_obj_set_size(btn, kScreenW - 40, 32);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_set_style_bg_color(btn, lv_color_hex(platformColor((Platform)i)), 0);
    lv_obj_add_event_cb(btn, wizardPlatformTapCb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    lv_obj_t *l = lv_label_create(btn);
    String txt = String(platformName((Platform)i)) +
                 (pdata[i].account.length() ? "  " LV_SYMBOL_OK : "");
    lv_label_set_text(l, txt.c_str());
    lv_obj_center(l);
    wizardBtnLabel[i] = l;
    y += 38;
  }
  if (stocksEnabled) {  // Stock codes entry
    lv_obj_t *sb = lv_btn_create(scr);
    lv_obj_set_size(sb, kScreenW - 40, 32);
    lv_obj_align(sb, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_set_style_bg_color(sb, lv_color_hex(stockThemeColor()), 0);
    lv_obj_add_event_cb(sb, wizardStocksTapCb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *sl = lv_label_create(sb);
    String stxt = String("Stocks") + (stockCodes.length() ? "  " LV_SYMBOL_OK : "");
    lv_label_set_text(sl, stxt.c_str());
    lv_obj_center(sl);
    y += 38;
  }

  lv_obj_t *done = lv_btn_create(scr);
  lv_obj_set_size(done, kScreenW - 40, 36);
  lv_obj_align(done, LV_ALIGN_BOTTOM_MID, 0, -6);
  lv_obj_set_style_bg_color(done, lv_color_hex(0x2E9E4F), 0);
  lv_obj_add_event_cb(done, wizardDoneCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *dl = lv_label_create(done);
  lv_label_set_text(dl, T("完成 / 跳过", "Done / Skip"));
  lv_obj_center(dl);
  return scr;
}

void wizardSelectChkCb(lv_event_t *e) {
  lv_obj_t *cb = lv_event_get_target(e);
  int p = (int)(intptr_t)lv_event_get_user_data(e);
  bool on = lv_obj_has_state(cb, LV_STATE_CHECKED);
  if (p == kManageTime) timeEnabled = on;
  else if (p == kManagePomo) pomodoroEnabled = on;
  else if (p == kManageStocks) stocksEnabled = on;
  else enabled[p] = on;
}

void wizardSelectNextCb(lv_event_t *e) {
  int count = (timeEnabled ? 1 : 0) + (pomodoroEnabled ? 1 : 0) + (stocksEnabled ? 1 : 0);
  for (int i = 0; i < kNumPlatforms; ++i) if (enabled[i]) count++;
  if (count == 0) {  // need at least one (time, pomodoro, platform or stocks)
    if (wizardHint) lv_obj_set_style_text_color(wizardHint, lv_color_hex(0xFF3B30), 0);
    return;
  }
  saveSettings();
  pushPage(buildWizardAccounts());  // step 2
}

// Add one checkbox row to the (scrollable) select container.
static void wizardSelectChk(lv_obj_t *box, const char *name, bool on, int id) {
  lv_obj_t *cb = lv_checkbox_create(box);
  lv_checkbox_set_text(cb, name);
  if (on) lv_obj_add_state(cb, LV_STATE_CHECKED);
  lv_obj_add_event_cb(cb, wizardSelectChkCb, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)id);
}

lv_obj_t *buildWizardSelect() {
  lv_obj_t *scr = makeScreen();
  lv_obj_t *t = lv_label_create(scr);
  lv_label_set_text(t, T("选择展示的页面", "Choose pages"));
  lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 8);

  wizardHint = lv_label_create(scr);
  lv_label_set_text(wizardHint, T("至少选择一个", "Pick at least one"));
  lv_obj_align(wizardHint, LV_ALIGN_TOP_MID, 0, 30);

  // Scrollable list so any number of pages fits above the Next button.
  lv_obj_t *box = lv_obj_create(scr);
  lv_obj_set_size(box, kScreenW - 20, 130);
  lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 52);
  lv_obj_set_style_border_width(box, 0, 0);
  lv_obj_set_style_pad_all(box, 6, 0);
  lv_obj_set_style_pad_row(box, 10, 0);
  lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);

  wizardSelectChk(box, "Time", timeEnabled, kManageTime);
  wizardSelectChk(box, "Pomodoro", pomodoroEnabled, kManagePomo);
  for (int i = 0; i < kNumPlatforms; ++i)
    if (platformUsable((Platform)i))
      wizardSelectChk(box, platformName((Platform)i), enabled[i], i);
  wizardSelectChk(box, "Stocks", stocksEnabled, kManageStocks);

  lv_obj_t *next = lv_btn_create(scr);
  lv_obj_set_size(next, kScreenW - 40, 42);
  lv_obj_align(next, LV_ALIGN_BOTTOM_MID, 0, -8);
  lv_obj_add_event_cb(next, wizardSelectNextCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *nl = lv_label_create(next);
  lv_label_set_text(nl, T("下一步", "Next"));
  lv_obj_center(nl);
  return scr;
}

// Replace the Wi-Fi/password pages with the platform-select step (leak-free).
void wizardGoPlatforms() {
  lv_obj_t *sel = buildWizardSelect();
  lv_obj_t *active = lv_scr_act();
  for (lv_obj_t *s : pageStack)
    if (s != active) lv_obj_del(s);
  pageStack.clear();
  pageStack.push_back(sel);
  lv_scr_load_anim(sel, LV_SCR_LOAD_ANIM_OVER_LEFT, 200, 0, true);  // del active
}

void wizardStartCb(lv_event_t *e) {
  webAfterWifi = false;
  openWifi();  // on-device setup: Wi-Fi -> choose platforms -> accounts
}

void wizardWebStartCb(lv_event_t *e) {
  webAfterWifi = true;
  openWifi();  // Wi-Fi -> then configure from a computer/phone browser
}

void openWizardWelcome() {
  wizardMode = true;
  lv_obj_t *scr = makeScreen();

  lv_obj_t *t = lv_label_create(scr);
  lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
  lv_label_set_text(t, T("欢迎", "Welcome"));
  lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 20);

  lv_obj_t *msg = lv_label_create(scr);
  lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(msg, kScreenW - 40);
  lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(msg, T("先连接 Wi-Fi，再设置要展示的平台。",
                           "Connect Wi-Fi, then set the platforms to show."));
  lv_obj_align(msg, LV_ALIGN_TOP_MID, 0, 64);

  lv_obj_t *web = lv_btn_create(scr);  // easier: configure from another device
  lv_obj_set_size(web, kScreenW - 60, 46);
  lv_obj_align(web, LV_ALIGN_BOTTOM_MID, 0, -68);
  lv_obj_add_event_cb(web, wizardWebStartCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *wl = lv_label_create(web);
  lv_label_set_text(wl, T("用其它设备设置", "Setup with other devices"));
  lv_obj_center(wl);

  lv_obj_t *btn = lv_btn_create(scr);
  lv_obj_set_size(btn, kScreenW - 60, 46);
  lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, 0, -12);
  lv_obj_set_style_bg_color(btn, lv_color_hex(0x444444), 0);
  lv_obj_add_event_cb(btn, wizardStartCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *bl = lv_label_create(btn);
  lv_label_set_text(bl, T("手动设置", "Manual setup"));
  lv_obj_center(bl);
  pushPage(scr);
}

}  // namespace

// ---------------------------------------------------------------------------
// Arduino entry points
// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  pinMode(kLedRedPin, OUTPUT);
  pinMode(kLedGreenPin, OUTPUT);
  pinMode(kLedBluePin, OUTPUT);
  rgbOff();
  rgbStartEffect(RGB_BOOT_GREEN);
  serviceRgb();
  pinMode(kBacklightPin, OUTPUT);
  digitalWrite(kBacklightPin, HIGH);

  tft.init();
  tft.invertDisplay(false);
  tft.setRotation(1);
  tft.initDMA();
  tft.startWrite();  // keep the SPI transaction open for the whole LVGL session
  initTouch();

  lv_init();
  // DMA-capable draw buffers on the heap (keeps the static segment small).
  // Secure the required primary buffer first; the old order allocated buffer 2
  // even when buffer 1 failed, which could consume the memory needed by the
  // smaller fallback. The second buffer is an optional performance upgrade.
  int bufLines = kBufLines;
  size_t bufPx = 0;
  while (!lvBuf && bufLines >= 20) {
    bufPx = (size_t)kScreenW * bufLines;
    lvBuf = (lv_color_t *)heap_caps_malloc(bufPx * sizeof(lv_color_t), MALLOC_CAP_DMA);
    if (!lvBuf) bufLines /= 2;
  }
  if (!lvBuf) {
    Serial.println("FATAL: no DMA memory for LVGL draw buffer");
    delay(1000);
    ESP.restart();
    return;
  }
  lvBuf2 = (lv_color_t *)heap_caps_malloc(bufPx * sizeof(lv_color_t), MALLOC_CAP_DMA);
  lv_disp_draw_buf_init(&draw_buf, lvBuf, lvBuf2, bufPx);

  static lv_disp_drv_t disp_drv;
  lv_disp_drv_init(&disp_drv);
  disp_drv.hor_res = kScreenW;
  disp_drv.ver_res = kScreenH;
  disp_drv.flush_cb = dispFlush;
  disp_drv.draw_buf = &draw_buf;
  disp_drv.monitor_cb = perfMonitorCb;  // feeds the Developer FPS/CPU overlay
  lv_disp_drv_register(&disp_drv);

  static lv_indev_drv_t indev_drv;
  lv_indev_drv_init(&indev_drv);
  indev_drv.type = LV_INDEV_TYPE_POINTER;
#ifdef NATIVE_SIM
  indev_drv.read_cb = nativePointerRead;
#else
  indev_drv.read_cb = touchRead;
#endif
  lv_indev_drv_register(&indev_drv);

  // Persistent network task on Core 0 (created early, when the heap is freest).
  xTaskCreatePinnedToCore(fetchTask, "fetch", 8192, NULL, 1, &fetchTaskH, 0);

  loadSettings();
  pomoLoadPhase(PH_FOCUS);           // idle preview shows the focus duration, not 00:00
  applyTimeConfig();                // set local TZ + start SNTP (syncs once online)
  fontUI = lv_font_montserrat_14;   // original default UI font (English build)
  lv_style_init(&styleFont);
  lv_style_set_text_font(&styleFont, &fontUI);
  applyTheme();
  buildHome();

  // FPS/CPU overlay on the top layer (above every screen); shown only when enabled.
  perfLabel = lv_label_create(lv_layer_top());
  lv_obj_set_style_bg_opa(perfLabel, LV_OPA_50, 0);
  lv_obj_set_style_bg_color(perfLabel, lv_color_black(), 0);
  lv_obj_set_style_text_color(perfLabel, lv_color_white(), 0);
  lv_obj_set_style_pad_all(perfLabel, 2, 0);
  lv_obj_set_style_text_font(perfLabel, &lv_font_montserrat_14, 0);
  lv_label_set_text(perfLabel, "");
  lv_obj_align(perfLabel, LV_ALIGN_BOTTOM_RIGHT, -2, -2);
  if (!devPerf) lv_obj_add_flag(perfLabel, LV_OBJ_FLAG_HIDDEN);

  lv_scr_load(scrHome);
  lv_refr_now(nullptr);
  Serial.printf("Largest free block: %u bytes\n", (unsigned)ESP.getMaxAllocHeap());

  if (!setupDone) {
    openWizardWelcome();  // first-run guided setup
  } else if (!connectSavedWiFi()) {
    openWifi();
  } else if (pdata[currentPlatform].account.length() > 0) {
    refreshPlatform(currentPlatform, true);
  }
  lastFetchMs = millis();
  lastRotateMs = millis();
  lastNtpMs = millis();
#ifdef NATIVE_SIM
  if (nativeShowDeveloperAtStartup()) openDeveloper();
  else if (nativeShowAboutAtStartup()) openAbout();
#endif
}

// Poll async Wi-Fi work; runs from loop() so the UI/spinner never blocks.
void serviceWifi() {
  if (wifiOp == WIFI_WAIT_FETCH) {
    if (!wifiScrRef) wifiOp = WIFI_IDLE;
    else if (!g_fetchBusy) beginWifiScan();
  } else if (wifiOp == WIFI_SCANNING) {
    int n = WiFi.scanComplete();
    if (n >= 0) {  // scan done (n networks)
      wifiOp = WIFI_IDLE;
      finishScan(n);
    } else if (millis() - wifiOpStart > 14000) {  // give up after timeout
      wifiOp = WIFI_IDLE;
      finishScan(WiFi.scanComplete() > 0 ? WiFi.scanComplete() : 0);
    }
    // -1 (running) / -2 (transient) -> keep waiting
  } else if (wifiOp == WIFI_CONNECTING) {
    if (WiFi.status() == WL_CONNECTED) {
      wifiOp = WIFI_IDLE;
      onWifiConnected(true);
    } else if (millis() - wifiOpStart > 12000) {
      wifiOp = WIFI_IDLE;
      onWifiConnected(false);
    }
  }
}

void loop() {
  serviceRgb();
  updateDevLedPreview();
  lv_timer_handler();
  serviceFetch();  // apply a finished async fetch + start its roll (smooth here)
  serviceWifi();
  if (webActive) webServer.handleClient();

  uint32_t now = millis();
  // Keep cached routing state aligned with the page that is truly visible.
  // This drives Time ticking, refresh selection, slideshow order, and the pen.
  if (lv_scr_act() == scrHome && !pomoFocusMode) syncHomeTileState();
  // Developer FPS/CPU overlay (computed over a ~500 ms window).
  if (devPerf && perfLabel && now - perfWinStart >= 500) {
    uint32_t win = now - perfWinStart;
    uint32_t fps = perfFrames * 1000UL / win;
    uint32_t cpu = perfBusyMs * 100UL / win;
    if (cpu > 100) cpu = 100;
    char b[28];
    snprintf(b, sizeof(b), "%lu FPS  %lu%%", (unsigned long)fps, (unsigned long)cpu);
    lv_label_set_text(perfLabel, b);
    perfFrames = 0; perfBusyMs = 0; perfWinStart = now;
  }
  // Keep the clock ticking while the Time page is on screen.
  if (currentIsTime && lv_scr_act() == scrHome) {
    static uint32_t lastClockMs = 0;
    if (now - lastClockMs >= 250) { updateTimeTile(); lastClockMs = now; }
  }
  // Pomodoro: auto-advance phases, and tick the focus view every ~250 ms.
  if (pomoRunning && (int32_t)(now - pomoPhaseEndMs) >= 0) pomoAdvancePhase(true);
  if (pomoFocusMode) {
    static uint32_t lastPomoMs = 0;
    if (now - lastPomoMs >= 250) { updatePomoUI(); lastPomoMs = now; }
  }
  // Periodic NTP re-sync (only when automatic; interval set in Refresh Settings).
  if (timeAuto && WiFi.status() == WL_CONNECTED && now - lastNtpMs >= ntpSyncMs) {
    applyTimeConfig();
    lastNtpMs = now;
  }
  // Auto refresh the currently shown page (stocks have their own interval).
  uint32_t interval = currentIsStocks ? stockRefreshMs : refreshMs;
  if (!currentIsTime && !currentIsPomo && !pomoFocusMode && !wizardMode && !g_fetchBusy &&
      wifiOp == WIFI_IDLE && autoRefreshOn && now - lastFetchMs >= interval) {
    if (currentIsStocks) {
      if (stockCodes.length() > 0) refreshStocks();
    } else if (pdata[currentPlatform].account.length() > 0) {
      refreshPlatform(currentPlatform, true);
    }
    lastFetchMs = now;
  }
  // Slideshow: advance to the next page (only if more than one). Suspended while
  // the pomodoro focus view is up — "番茄钟开启后滚动会消失".
  if (slideshowOn && tileCount > 1 && wifiOp == WIFI_IDLE && !pomoFocusMode &&
      lv_scr_act() == scrHome && now - lastRotateMs >= rotateMs) {
    int active = activeHomeTileIndex();
    if (active < 0) active = currentTileIdx;
    int next = (active + 1) % tileCount;
    lv_obj_set_tile_id(tileView, next, 0, LV_ANIM_ON);
    lastRotateMs = now;
  }
  delay(2);
}
