// TrailEye camera trap firmware (EEE309). Server protocol: TrailEye_Kod/PROTOKOL.md
// One wake = one pass through setup(): confirm PIR with LiDAR, photo burst, save to SD, upload, deep sleep.
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <SD_MMC.h>
#include <Preferences.h>
#include <Ticker.h>
// esp32-camera and Adafruit Unified Sensor both define sensor_t; the camera API is plain C, so renaming its typedef is safe.
#define sensor_t camera_sensor_t
#include <esp_camera.h>
#undef sensor_t
#include <esp_sleep.h>
#include <driver/rtc_io.h>
#include <VL53L0X.h>
#include <BH1750.h>
#include <Adafruit_BMP280.h>
#include <Adafruit_ADS1X15.h>
#include <algorithm>
#include <vector>
#include "config.h"

#define FW_VERSION "0.1.0"
const int PHOTOS = 3;                   // protocol accepts photos 1..3
const int LIDAR_OUT_MM = 8190;          // protocol value for "nothing in range"
const time_t VALID_EPOCH = 1735689600;  // 2025-01-01: the clock counts as set after this

RTC_DATA_ATTR int backgroundMm = -1;  // empty-scene distance; survives deep sleep, lost on any reset
RTC_DATA_ATTR bool night = false;     // last day/night state, for the lux hysteresis

VL53L0X lidar;
BH1750 lightMeter;
Adafruit_BMP280 bmp;
Adafruit_ADS1115 ads;
Ticker flashGuard;

bool lidarOk = false;
int lidarErrors = 0;
int ring[5], ringCount = 0;  // last 5 valid LiDAR readings

struct Event {
  uint32_t seq = 0;
  String name;  // SD folder, e.g. "000123"
  time_t capturedAt = 0;
  uint32_t capturedMs = 0;
  bool night = false, flash = false;
  float lux = NAN, tempC = NAN, pressureHpa = NAN, batteryV = NAN;
  int distanceMm = -1;
  const char* trigger = nullptr;
  int photos = 0, w = 0, h = 0;
};

volatile bool flashIsOn = false;
bool pirHigh = true;  // ext0 woke us on HIGH, so the PIR has been HIGH since boot at least
uint32_t pirHighSince = 0;

void flashOff() {
  digitalWrite(PIN_FLASH, LOW);
  flashIsOn = false;
}

void flashOn() {
  digitalWrite(PIN_FLASH, HIGH);
  flashIsOn = true;
  flashGuard.once_ms(FLASH_MAX_MS, flashOff);  // fires even if a camera call blocks
}

// Status light without a serial port (battery use): power-on = 2 blinks, brownout restart = 5 fast, PIR seen by day = 1.
void blink(int n, int ms) {
  for (int i = 0; i < n; i++) {
    digitalWrite(PIN_FLASH, HIGH);
    delay(ms);
    digitalWrite(PIN_FLASH, LOW);
    delay(ms);
  }
}

// True once the PIR has stayed HIGH for PIR_HOLD_MS (the first half of the second detection).
bool pirHeld() {
  bool pir = digitalRead(PIN_PIR);
  if (pir && !pirHigh) pirHighSince = millis();
  pirHigh = pir;
  return pirHigh && millis() - pirHighSince >= PIR_HOLD_MS;
}

// Bus errors come and go on this breadboard, so each sensor gets I2C_TRIES attempts.
// Low-resolution one-shot (~24 ms): fast enough to decide on the flash before the camera starts.
float readLux() {
  for (int i = 0; i < I2C_TRIES; i++) {
    if (lightMeter.begin(BH1750::ONE_TIME_LOW_RES_MODE, BH1750_ADDR, &Wire)) {
      while (!lightMeter.measurementReady(true)) delay(1);
      float lux = lightMeter.readLightLevel();
      if (lux >= 0) return lux;
    }
    Serial.printf("BH1750 try %d failed\n", i + 1);
  }
  return NAN;
}

bool initCamera() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = CAM_Y2;
  c.pin_d1 = CAM_Y3;
  c.pin_d2 = CAM_Y4;
  c.pin_d3 = CAM_Y5;
  c.pin_d4 = CAM_Y6;
  c.pin_d5 = CAM_Y7;
  c.pin_d6 = CAM_Y8;
  c.pin_d7 = CAM_Y9;
  c.pin_xclk = CAM_XCLK;
  c.pin_pclk = CAM_PCLK;
  c.pin_vsync = CAM_VSYNC;
  c.pin_href = CAM_HREF;
  c.pin_sccb_sda = CAM_SIOD;
  c.pin_sccb_scl = CAM_SIOC;
  c.pin_pwdn = CAM_PWDN;
  c.pin_reset = CAM_RESET;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = CAM_FRAME_SIZE;
  c.jpeg_quality = CAM_JPEG_QUALITY;
  c.fb_count = 2;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;
  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) {
    Serial.printf("camera init failed: 0x%x\n", err);
    return false;
  }
  camera_sensor_t* s = esp_camera_sensor_get();
  s->set_vflip(s, CAM_VFLIP);
  s->set_hmirror(s, CAM_HMIRROR);
  return true;
}

bool initLidar() {
  lidar.setTimeout(100);
  bool ok = false;
  for (int i = 0; i < I2C_TRIES && !ok; i++) {
    // Hard reset through XSHUT so a failed try never leaves the sensor half configured.
    digitalWrite(PIN_LIDAR_XSHUT, LOW);
    delay(2);
    digitalWrite(PIN_LIDAR_XSHUT, HIGH);
    delay(2);  // boot 1.2 ms max
    // The first transfer after a bus pause fails (see lidarMedian) and init() checks the model id with its first
    // read, so spend it on a throwaway read. Never print between VL53L0X transfers: a log line is a ~10 ms pause.
    lidar.readReg(VL53L0X::IDENTIFICATION_MODEL_ID);
    uint32_t t0 = millis();
    ok = lidar.init();
    if (!ok) {
      // Model id 0xEE = it answered but init failed; ~0 ms = model id check failed, >= ~100 ms = a calibration timed out.
      uint8_t id = lidar.readReg(VL53L0X::IDENTIFICATION_MODEL_ID);
      Serial.printf("VL53L0X try %d failed (model id 0x%02X, i2c status %u, init %lu ms)\n", i + 1, id,
                    lidar.last_status, (unsigned long)(millis() - t0));
    }
  }
  if (!ok) {
    Serial.println("VL53L0X missing, PIR-only");
    return false;
  }
  // Pololu long-range profile: ~2 m reach at the cost of more noise.
  lidar.setSignalRateLimit(0.1);
  lidar.setVcselPulsePeriod(VL53L0X::VcselPeriodPreRange, 18);
  lidar.setVcselPulsePeriod(VL53L0X::VcselPeriodFinalRange, 14);
  lidar.setMeasurementTimingBudget(LIDAR_BUDGET_US);
  lidar.startContinuous();
  return true;
}

// Adds one reading (blocks ~one ranging period) and returns the median of the last 5, or -1 until there are 5.
int lidarMedian() {
  // Measured on this board: after >= ~10 ms without bus traffic the first transfer to the VL53L0X fails
  // (Wire status 4) and the next ones work, so a reading after a pause starts with a throwaway read.
  static uint32_t lastMs = 0;
  if (millis() - lastMs > 5) lidar.readReg(VL53L0X::IDENTIFICATION_MODEL_ID);
  uint16_t mm = lidar.readRangeContinuousMillimeters();
  lastMs = millis();
  if (lidar.timeoutOccurred()) {
    if (++lidarErrors >= LIDAR_MAX_ERRORS) {
      lidarOk = false;
      Serial.println("VL53L0X keeps failing, PIR-only");
    }
    return -1;
  }
  lidarErrors = 0;
  ring[ringCount++ % 5] = mm > LIDAR_MAX_MM ? LIDAR_OUT_MM : mm;
  if (ringCount < 5) return -1;
  int s[5];
  std::copy(ring, ring + 5, s);
  std::sort(s, s + 5);
  return s[2];
}

// Second detection: PIR held HIGH for PIR_HOLD_MS and the LiDAR median away from the background.
// Returns the trigger name, or nullptr when CONFIRM_WINDOW_MS passes (the background is then refreshed).
const char* confirm(int& median) {
  int lastValid = -1;
  while (millis() < CONFIRM_WINDOW_MS) {
    bool held = pirHeld();
    // shortcut: no background (LiDAR failed at cold boot) means PIR-only until the next reset, re-learn on wake if that matters
    if (!lidarOk || backgroundMm < 0) {
      median = -1;
      if (held) return "pir-only";
      delay(10);
      continue;
    }
    median = lidarMedian();
    if (median < 0) continue;
    lastValid = median;
    if (held && abs(median - backgroundMm) >= LIDAR_DELTA_MM) return "pir+lidar";
  }
  if (lastValid >= 0) backgroundMm = lastValid;
  return nullptr;
}

// Waits until `until` (millis) and samples the LiDAR meanwhile, so the second detection is judged at the same moment
// as the photos. Sets e.trigger (and e.distanceMm) as soon as it is confirmed.
void waitSampling(Event& e, uint32_t until) {
  while ((int32_t)(until - millis()) > 0) {
    bool held = pirHeld();
    bool lidarConfirmed = e.trigger && strcmp(e.trigger, "pir+lidar") == 0;
    if (lidarOk && (int32_t)(until - millis()) > LIDAR_BUDGET_US / 1000 + 5) {  // a reading still fits before `until`
      int m = lidarMedian();
      // Keep measuring through the burst (distance for the size estimate); after a LiDAR confirmation keep that distance.
      if (m >= 0 && !lidarConfirmed) e.distanceMm = m < LIDAR_OUT_MM ? m : -1;
      if (!e.trigger && m >= 0 && held && backgroundMm >= 0 && abs(m - backgroundMm) >= LIDAR_DELTA_MM) e.trigger = "pir+lidar";
      continue;
    }
    if (!e.trigger && held && (!lidarOk || backgroundMm < 0)) e.trigger = "pir-only";
    delay(1);
  }
}

// Burst of PHOTOS frames copied to PSRAM (the driver only has 2 buffers). At night the flash is either already on
// (wake path: switched on before the camera started) or switched on here with a short lead for the exposure.
void captureBurst(Event& e, uint8_t* jpg[], size_t len[], uint32_t camReadyAt) {
  for (int i = 0; i < e.photos; i++) free(jpg[i]);  // a later burst replaces an earlier one
  e.photos = 0;
  e.flash = e.night;
  if (e.night && !flashIsOn) {
    flashOn();
    waitSampling(e, millis() + FLASH_LEAD_MS);
    for (int i = 0; i < FLASH_DISCARD_FRAMES; i++) {
      if (camera_fb_t* fb = esp_camera_fb_get()) esp_camera_fb_return(fb);
    }
  }
  // GRAB_LATEST keeps overwriting, so frames from this settle time are dropped by the driver.
  waitSampling(e, camReadyAt + CAM_WARMUP_MS);
  digitalWrite(PIN_T1, HIGH);  // T1 probe; the returned frame's exposure is within about one frame period of this edge
  uint32_t t0 = millis();
  for (int i = 0; i < PHOTOS; i++) {
    waitSampling(e, t0 + i * BURST_GAP_MS);
    camera_fb_t* fb = esp_camera_fb_get();
    if (!fb) {
      Serial.println("frame grab failed");
      continue;
    }
    if (e.photos == 0) {
      e.capturedMs = millis();
      time_t now = time(nullptr);
      e.capturedAt = now >= VALID_EPOCH ? now : 0;
    }
    if ((jpg[e.photos] = (uint8_t*)ps_malloc(fb->len))) {
      memcpy(jpg[e.photos], fb->buf, fb->len);
      len[e.photos++] = fb->len;
      e.w = fb->width;
      e.h = fb->height;
    }
    esp_camera_fb_return(fb);
  }
  flashOff();
  flashGuard.detach();
  digitalWrite(PIN_T1, LOW);
}

void readEnv(Event& e) {
  bool bmpOk = false;
  for (int i = 0; i < I2C_TRIES && !(bmpOk = bmp.begin(BMP280_ADDR)); i++) Serial.printf("BMP280 try %d failed\n", i + 1);
  if (bmpOk) {
    // Forced mode: one measurement, then the sensor sleeps again (keeps deep-sleep current low).
    bmp.setSampling(Adafruit_BMP280::MODE_FORCED, Adafruit_BMP280::SAMPLING_X2, Adafruit_BMP280::SAMPLING_X16,
                    Adafruit_BMP280::FILTER_OFF);
    if (bmp.takeForcedMeasurement()) {
      e.tempC = bmp.readTemperature();
      e.pressureHpa = bmp.readPressure() / 100;
    }
  } else {
    Serial.println("BMP280 missing");
  }
  bool adsOk = false;
  for (int i = 0; i < I2C_TRIES && !(adsOk = ads.begin(ADS1115_ADDR)); i++) Serial.printf("ADS1115 try %d failed\n", i + 1);
  if (adsOk) {
    ads.setGain(GAIN_ONE);  // +-4.096 V range; the divided cell is at most 2.1 V
    e.batteryV = ads.computeVolts(ads.readADC_SingleEnded(0)) * BATTERY_DIVIDER;
  } else {
    Serial.println("ADS1115 missing");
  }
}

String num(float v, int digits) {
  return isnan(v) ? String("null") : String(v, digits);
}

// Body of POST /api/events (PROTOKOL.md), stored as meta.json; age_s is added at send time.
String metaJson(const Event& e) {
  char b[600];
  snprintf(b, sizeof b,
           "{\"device\":\"%s\",\"seq\":%lu,\"captured_at\":%lld,\"night\":%s,\"flash\":%s,\"lux\":%s,"
           "\"temp_c\":%s,\"pressure_hpa\":%s,\"distance_mm\":%d,\"background_mm\":%d,\"trigger\":\"%s\","
           "\"battery_v\":%s,\"photos\":%d,\"frame_w\":%d,\"frame_h\":%d,\"fw\":\"%s\"}",
           DEVICE_NAME, (unsigned long)e.seq, (long long)e.capturedAt, e.night ? "true" : "false",
           e.flash ? "true" : "false", num(e.lux, 1).c_str(), num(e.tempC, 1).c_str(), num(e.pressureHpa, 1).c_str(),
           e.distanceMm, backgroundMm, e.trigger, num(e.batteryV, 2).c_str(), e.photos, e.w, e.h, FW_VERSION);
  return b;
}

bool writeFile(const String& path, const uint8_t* data, size_t len) {
  File f = SD_MMC.open(path, FILE_WRITE);
  bool ok = f && f.write(data, len) == len;
  f.close();
  if (!ok) Serial.printf("SD write failed: %s\n", path.c_str());
  return ok;
}

bool writeMeta(const Event& e) {
  String meta = metaJson(e);
  return writeFile("/events/" + e.name + "/meta.json", (const uint8_t*)meta.c_str(), meta.length());
}

// Photos first, meta.json last: a folder without meta.json is an interrupted save and is skipped on upload.
void saveEvent(const Event& e, uint8_t* jpg[], size_t len[]) {
  String dir = "/events/" + e.name;
  SD_MMC.mkdir("/events");
  SD_MMC.mkdir(dir);
  for (int i = 0; i < e.photos; i++) writeFile(dir + "/" + (i + 1) + ".jpg", jpg[i], len[i]);
  if (writeMeta(e)) Serial.printf("saved %s\n", dir.c_str());
}

// Collects unsent event folders (oldest first) and returns the highest seq on the card.
uint32_t scanEvents(std::vector<String>& pending) {
  uint32_t maxSeq = 0;
  File root = SD_MMC.open("/events");
  bool isDir = false;
  // shortcut: walks every folder each wake; fine for thousands of events, keep an index file if it gets slow
  for (String p = root ? root.getNextFileName(&isDir) : String(); p.length(); p = root.getNextFileName(&isDir)) {
    if (!isDir) continue;
    String name = p.substring(p.lastIndexOf('/') + 1);
    maxSeq = std::max<uint32_t>(maxSeq, name.toInt());
    if (!SD_MMC.exists("/events/" + name + "/sent")) pending.push_back(name);
  }
  std::sort(pending.begin(), pending.end());
  return maxSeq;
}

int post(const String& path, const char* type, uint8_t* body, size_t len, String* resp) {
  HTTPClient http;
  http.begin(String("http://") + SERVER_IP + ":" + SERVER_PORT + path);
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Content-Type", type);
  http.addHeader("X-TrailEye-Key", TRAILEYE_KEY);
  int code = http.POST(body, len);  // sets Content-Length
  if (resp) *resp = http.getString();
  http.end();
  Serial.printf("POST %s -> %d\n", path.c_str(), code);
  return code;
}

// A missing photo file is skipped (the camera gave fewer frames); a failed POST returns false.
bool sendPhoto(const String& dir, const String& id, int n) {
  File f = SD_MMC.open(dir + "/" + n + ".jpg");
  if (!f) return true;
  size_t len = f.size();
  uint8_t* buf = (uint8_t*)ps_malloc(len);
  bool ok = buf && f.read(buf, len) == len &&
            post("/api/events/" + id + "/photos/" + n, "image/jpeg", buf, len, nullptr) == 200;
  free(buf);
  f.close();
  return ok;
}

const char* wifiStatusName(wl_status_t s) {
  switch (s) {
    case WL_NO_SSID_AVAIL: return "SSID not found";
    case WL_CONNECT_FAILED: return "connect failed (wrong password?)";
    case WL_CONNECTION_LOST: return "connection lost";
    case WL_DISCONNECTED: return "disconnected (wrong password or out of range?)";
    case WL_IDLE_STATUS: return "idle";
    default: return "unknown";
  }
}

// Joins the hotspot and sets the clock; fills cur->capturedAt if the clock was unknown at capture time.
bool wifiConnect(Event* cur) {
  delay(100);  // let the 5 V rail recover after the SD writes before the radio starts (largest current peak)
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);  // lower current peaks on the battery; the phone hotspot is close by
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (uint32_t t = millis(); WiFi.status() != WL_CONNECTED && millis() - t < WIFI_TIMEOUT_MS;) delay(100);
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("Wi-Fi failed: %s (%d). ESP32 yalnız 2.4 GHz: iPhone'da 'Uyumluluğu En Üst Düzeye Çıkar' açık olmalı\n",
                  wifiStatusName(WiFi.status()), WiFi.status());
    WiFi.mode(WIFI_OFF);
    return false;
  }
  Serial.printf("Wi-Fi up, IP %s\n", WiFi.localIP().toString().c_str());
  configTime(0, 0, NTP_SERVER);  // UTC; the RTC then keeps time through deep sleep
  for (uint32_t t = millis(); time(nullptr) < VALID_EPOCH && millis() - t < NTP_TIMEOUT_MS;) delay(50);
  if (cur && cur->capturedAt == 0 && time(nullptr) >= VALID_EPOCH) cur->capturedAt = time(nullptr) - (millis() - cur->capturedMs) / 1000;
  return true;
}

void wifiOff() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

// POST /api/events; returns the event id from {"id":"..."}, or "" on failure.
String postMeta(String meta) {
  String resp;
  if (post("/api/events", "application/json", (uint8_t*)meta.c_str(), meta.length(), &resp) != 200) return "";
  int k = resp.indexOf("\"id\"");
  int a = resp.indexOf('"', resp.indexOf(':', k) + 1);
  return k < 0 ? String() : resp.substring(a + 1, resp.indexOf('"', a + 1));
}

String withAge(const String& meta, const Event& e) {
  return "{\"age_s\":" + String((millis() - e.capturedMs) / 1000) + "," + meta.substring(1);
}

// No SD card: send this wake's event straight from PSRAM so it is not lost (nothing is kept for a retry).
void sendFromRam(Event& e, uint8_t* jpg[], size_t len[]) {
  if (!wifiConnect(&e)) return;
  String id = postMeta(withAge(metaJson(e), e));
  int sent = 0;
  for (int i = 0; id.length() && i < e.photos; i++) {
    if (post("/api/events/" + id + "/photos/" + (i + 1), "image/jpeg", jpg[i], len[i], nullptr) == 200) sent++;
  }
  Serial.printf("sent from memory (no SD): %s, %d of %d photos\n", id.length() ? id.c_str() : "meta failed", sent,
                e.photos);
  wifiOff();
}

// Uploads pending folders oldest first; stops at the first failure so the rest wait for the next wake.
void upload(std::vector<String>& pending, Event* cur) {
  if (pending.empty()) return;
  bool hadTime = cur && cur->capturedAt != 0;
  if (!wifiConnect(cur)) return;
  if (cur && !hadTime && cur->capturedAt != 0) writeMeta(*cur);

  int sent = 0;
  for (const String& name : pending) {
    if (sent == MAX_UPLOADS_PER_WAKE) break;
    String dir = "/events/" + name;
    File f = SD_MMC.open(dir + "/meta.json");
    if (!f) {
      Serial.printf("%s has no meta.json, skipped\n", dir.c_str());
      continue;
    }
    String meta = f.readString();
    f.close();
    // Only this wake's event knows its age; the server uses it when captured_at is 0.
    if (cur && name == cur->name) meta = withAge(meta, *cur);
    String id = postMeta(meta);
    bool ok = id.length() > 0;
    for (int n = 1; ok && n <= PHOTOS; n++) ok = sendPhoto(dir, id, n);
    if (!ok) break;
    SD_MMC.open(dir + "/sent", FILE_WRITE).close();
    sent++;
  }
  Serial.printf("uploaded %d of %u pending\n", sent, (unsigned)pending.size());
  wifiOff();
}

// Flash and LiDAR stay off through deep sleep via pad hold; PIR HIGH wakes us.
void sleepNow() {
  flashOff();
  digitalWrite(PIN_LIDAR_XSHUT, LOW);
  digitalWrite(PIN_T1, LOW);
  // A PIR still HIGH would wake us at once (HC-SR505 holds ~8 s after motion); sleep anyway after the limit.
  // shortcut: waits awake at full clock, use light sleep with a GPIO wake if the energy budget needs it
  for (uint32_t t = millis(); digitalRead(PIN_PIR) && millis() - t < PIR_LOW_WAIT_MS;) delay(50);
  gpio_hold_en((gpio_num_t)PIN_FLASH);
  gpio_hold_en((gpio_num_t)PIN_LIDAR_XSHUT);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_PIR, 1);
  rtc_gpio_pullup_dis((gpio_num_t)PIN_PIR);
  rtc_gpio_pulldown_en((gpio_num_t)PIN_PIR);
  Serial.printf("deep sleep after %lu ms\n", millis());
  Serial.flush();
  esp_deep_sleep_start();
}

void setup() {
  // Flash off and probe low before anything can fail, then release the deep-sleep pad holds.
  pinMode(PIN_FLASH, OUTPUT);
  digitalWrite(PIN_FLASH, LOW);
  pinMode(PIN_T1, OUTPUT);
  digitalWrite(PIN_T1, LOW);
  pinMode(PIN_LIDAR_XSHUT, OUTPUT);
  digitalWrite(PIN_LIDAR_XSHUT, HIGH);  // VL53L0X on
  gpio_hold_dis((gpio_num_t)PIN_FLASH);
  gpio_hold_dis((gpio_num_t)PIN_LIDAR_XSHUT);
  pinMode(PIN_PIR, INPUT_PULLDOWN);
  Serial.begin(115200);

  bool woke = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0;
  esp_reset_reason_t why = esp_reset_reason();
  Serial.printf("\nTrailEye %s: %s (reset reason %d%s)\n", FW_VERSION, woke ? "PIR wake" : "cold boot", why,
                why == ESP_RST_BROWNOUT ? ", BROWNOUT: supply voltage dropped" : "");
  if (!woke) blink(why == ESP_RST_BROWNOUT ? 5 : 2, why == ESP_RST_BROWNOUT ? 80 : 150);
  Wire.begin(PIN_SDA, PIN_SCL);
  if (!woke) {  // wiring self-check on cold boot; expected 0x23 BH1750, 0x29 VL53L0X, 0x48 ADS1115, 0x77 BMP280
    Serial.print("I2C:");
    for (uint8_t a = 1; a < 127; a++) {
      Wire.beginTransmission(a);
      if (Wire.endTransmission() == 0) Serial.printf(" 0x%02X", a);
    }
    Serial.println();
  }
  // Photos first, confirmation alongside: the night flash goes on before the camera starts (its exposure settles
  // under the flash while it boots) and the LiDAR is sampled between frames, so the photos show what triggered us.
  float lux = readLux();
  if (lux < NIGHT_LUX) night = true;
  else if (lux > DAY_LUX) night = false;  // in between, or no reading: keep the last state
  uint32_t tLux = millis();
  Event e;
  e.night = night;
  e.lux = lux;
  // DEMO_RESET_CAPTURE: the RST button (or plugging in) also takes and sends photos, without the PIR.
  bool shoot = woke || DEMO_RESET_CAPTURE;
  if (shoot && night) flashOn();
  else if (woke) blink(1, 40);  // by day: a short pulse so people see they were detected
  bool camOk = shoot && initCamera();
  uint32_t camReadyAt = millis();
  if (!camOk) flashOff();
  lidarOk = initLidar();
  uint32_t tLidar = millis();
  Serial.printf("lux %.1f -> %s\n", lux, night ? "night" : "day");

  uint8_t* jpg[PHOTOS];
  size_t len[PHOTOS];
  if (!woke) {
    // Cold boot: the scene in front of the LiDAR is assumed empty now (also before a DEMO_RESET_CAPTURE shot).
    for (int i = 0; i < 15 && lidarOk && backgroundMm < 0; i++) backgroundMm = lidarMedian();
    Serial.printf("background %d mm\n", backgroundMm);
  }
  if (shoot) {
    time_t now = time(nullptr);  // replaced by the first photo's time when the camera works
    e.capturedAt = now >= VALID_EPOCH ? now : 0;
    e.capturedMs = millis();
    if (camOk) captureBurst(e, jpg, len, camReadyAt);
    Serial.printf("timing ms from app start: lux %lu, camera ready %lu, lidar ready %lu, first photo %lu, %s\n",
                  (unsigned long)tLux, (unsigned long)camReadyAt, (unsigned long)tLidar, (unsigned long)e.capturedMs,
                  e.trigger ? "confirmed during the burst" : "not confirmed yet");
    // Every PIR wake is kept and sent (decided 2026-12-14 for the demo): "pir+lidar" when the LiDAR confirmed during
    // the burst, otherwise "pir-only" (the site can tell them apart, so the empty-capture rate stays measurable).
    if (!e.trigger) e.trigger = "pir-only";
    digitalWrite(PIN_LIDAR_XSHUT, LOW);  // not needed for the rest of this wake
    if (camOk) esp_camera_deinit();
    readEnv(e);
    Serial.printf("event %s: %d photos, distance %d mm, background %d mm\n", e.trigger, e.photos, e.distanceMm,
                  backgroundMm);
  }

  // Everything is saved to SD before any Wi-Fi, so a network failure loses nothing.
  SD_MMC.setPins(SD_CLK, SD_CMD, SD_D0);
  delay(100);  // let the 5 V rail recover after the camera before the SD card's inrush
  bool sdOk = SD_MMC.begin("/sdcard", true);
  std::vector<String> pending;
  uint32_t maxSeq = sdOk ? scanEvents(pending) : 0;
  if (e.trigger) {
    Preferences prefs;
    prefs.begin("traileye");
    e.seq = std::max<uint32_t>(prefs.getUInt("seq", 0), maxSeq) + 1;  // SD max too, so an NVS erase never reuses a folder
    prefs.putUInt("seq", e.seq);
    prefs.end();
    char name[8];
    snprintf(name, sizeof name, "%06lu", (unsigned long)e.seq);
    e.name = name;
  }
  if (!sdOk) {
    Serial.println("SD mount failed: card missing or loose? Sending this event without saving it");
    if (e.trigger) sendFromRam(e, jpg, len);
    sleepNow();
  }
  if (e.trigger) {
    saveEvent(e, jpg, len);
    pending.push_back(e.name);
  }
  upload(pending, e.trigger ? &e : nullptr);
  sleepNow();
}

void loop() {}  // never reached: setup() always ends in deep sleep
