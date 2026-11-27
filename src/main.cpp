#include <Arduino.h>
#include <Adafruit_MLX90614.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <PsychicHttp.h>
#include <PsychicMqttClient.h>
#include <RTClib.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <esp_heap_caps.h>

#include "echo_core.h"
#include "emqx_ca.h"
#include "svelteesp32.h"

#if __has_include("secrets.h")
  #include "secrets.h"
#endif

// Without credentials the firmware still builds and boots into a setup AP, so the UI is reachable.
#ifndef ECHO_WIFI_SSID
  #define ECHO_WIFI_SSID ""
  #define ECHO_WIFI_PASS ""
  #define ECHO_MQTT_USER ""
  #define ECHO_MQTT_PASS ""
  #define ECHO_AP_PASS "echo-setup"
#endif

// Firebase Realtime Database node for threshold alerts. PATCH merges into the node,
// so the record survives without rewriting siblings. Editable at runtime via echo/config.
#ifndef ECHO_ALERT_URL
  #define ECHO_ALERT_URL \
    "https://garudaoperationiot-default-rtdb.asia-southeast1.firebasedatabase.app/missions/team17.json"
#endif
#ifndef ECHO_TEAM
  #define ECHO_TEAM "team17"
#endif

namespace {

// L298N wiring from the reference pin map.
constexpr uint8_t PIN_IN1 = 27;
constexpr uint8_t PIN_IN2 = 26;
constexpr uint8_t PIN_IN3 = 25;
constexpr uint8_t PIN_IN4 = 33;
constexpr uint8_t PIN_ENA = 14;
constexpr uint8_t PIN_ENB = 12;

// MLX90614 (0x5A) and DS3231 (0x68) share one I2C bus.
constexpr uint8_t PIN_SDA = 21;
constexpr uint8_t PIN_SCL = 22;

// microSD on SPI. These are the ESP32 VSPI defaults, so the module wires straight in.
constexpr uint8_t PIN_SD_SCK = 18;
constexpr uint8_t PIN_SD_MISO = 19;
constexpr uint8_t PIN_SD_MOSI = 23;
constexpr uint8_t PIN_SD_CS = 5;

// MG995 signal wires: ARM lifts the mount, GRIP opens/closes the claw. Power
// comes from a separate 5-6 V supply, not the board.
constexpr uint8_t PIN_SERVO_ARM = 16;
constexpr uint8_t PIN_SERVO_GRIP = 17;

constexpr uint32_t PWM_HZ = 20000;
constexpr uint8_t PWM_BITS = 8;
constexpr int PWM_MAX = 255;

// 50 Hz with 16-bit duty: 20000 us period maps to 65535 counts.
constexpr uint32_t SERVO_HZ = 50;
constexpr uint8_t SERVO_BITS = 16;
constexpr uint32_t SERVO_MAX_DUTY = (1u << SERVO_BITS) - 1u;

constexpr uint32_t CMD_TIMEOUT_MS = 1200;   // hold-to-drive: stop when commands stop
constexpr int RAMP_STEP_DEFAULT = 25;       // percent per ramp tick
constexpr uint32_t RAMP_MS_DEFAULT = 15;    // ms between ramp ticks
constexpr int BRAKE_PCT_DEFAULT = 60;       // extra decel strength when slowing down
constexpr uint32_t COAST_MS_DEFAULT = 150;  // glide kept after an explicit release
constexpr uint32_t COAST_MS_MAX = 800;
constexpr uint32_t STATE_HEARTBEAT_MS = 5000;
constexpr uint32_t WIFI_RETRY_MS = 5000;

constexpr float THRESHOLD_C_DEFAULT = 50.0f;
constexpr float THRESHOLD_HYSTERESIS_C = 2.0f;
constexpr uint32_t TELEMETRY_MS_DEFAULT = 2000;
constexpr uint32_t LOG_MS_DEFAULT = 1000;
constexpr int TURN_PCT_DEFAULT = 60;  // inner wheel speed, percent of the outer one

// Degrees one click or one hold tick adds to ARM/GRIP on the dashboard. The
// device stores it; the UI does the stepping.
constexpr int SERVO_STEP_DEFAULT = 5;
constexpr int SERVO_STEP_MAX = 45;

constexpr size_t JOB_TEXT_MAX = 224;
constexpr size_t LOG_QUEUE_DEPTH = 8;
constexpr uint32_t ALERT_MIN_FREE_HEAP = 60000;  // a TLS handshake needs ~40 kB

constexpr const char* LOG_PATH = "/echo_log.csv";
constexpr const char* LOG_HEADER = "ms,iso8601,tObj,tAmb,move,speed,arm,grip,alert";

constexpr const char* MQTT_HOST = "z16bf613.ala.asia-southeast1.emqxsl.com";
constexpr const char* TOPIC_CMD = "echo/cmd";
constexpr const char* TOPIC_STATE = "echo/state";
constexpr const char* TOPIC_PROBE = "echo/probe";
constexpr const char* TOPIC_TELEMETRY = "echo/telemetry";
constexpr const char* TOPIC_CONFIG = "echo/config";
constexpr const char* TOPIC_ALERT = "echo/alert";
constexpr const char* TOPIC_AVAILABILITY = "echo/availability";
constexpr const char* AP_SSID = "echo-setup";

constexpr bool MQTT_ENABLED = sizeof(ECHO_MQTT_PASS) > 1;

constexpr size_t ALERT_URL_MAX = 160;
static_assert(sizeof(ECHO_ALERT_URL) <= ALERT_URL_MAX, "ECHO_ALERT_URL does not fit in Shared");

PsychicHttpServer server(80);
PsychicMqttClient mqtt;
Adafruit_MLX90614 mlx;
RTC_DS3231 rtc;
Preferences prefs;

struct Shared {
  echo::Motors target;
  echo::Motors actual;
  char move[8] = "stop";
  int speed = 60;
  int throttle = 0;  // -100..100, last analog drive input
  int steer = 0;     // -100..100, positive is right
  int arm = 90;   // 0 down .. 180 up
  int grip = 0;   // 0 open .. 70 closed
  uint32_t lastCommand = 0;
  uint32_t cmdCount = 0;
  uint64_t rxUs = 0;        // esp_timer at MQTT callback entry
  uint64_t applyDoneUs = 0;
  uint32_t parseUs = 0;
  uint32_t applyUs = 0;
  uint32_t probeCmd = 0;    // nonzero: emit echo/probe after the next state
  bool dirty = false;
  bool mqttConnected = false;

  // Config, persisted to NVS.
  float thresholdC = THRESHOLD_C_DEFAULT;
  uint32_t telemetryMs = TELEMETRY_MS_DEFAULT;
  uint32_t logMs = LOG_MS_DEFAULT;
  int turnPct = TURN_PCT_DEFAULT;
  int rampStep = RAMP_STEP_DEFAULT;
  uint32_t rampMs = RAMP_MS_DEFAULT;
  int brakePct = BRAKE_PCT_DEFAULT;
  uint32_t coastMs = COAST_MS_DEFAULT;
  int servoStep = SERVO_STEP_DEFAULT;
  uint32_t coastUntil = 0;  // millis deadline; 0 means no glide pending
  bool alertEnabled = true;
  char alertUrl[ALERT_URL_MAX] = ECHO_ALERT_URL;

  // Last sensor sample.
  float tObj = NAN;
  float tAmb = NAN;
  char rtcIso[24] = "";
  bool rtcOk = false;
  bool i2cOk = false;
  bool sdOk = false;
  uint32_t logLines = 0;
  bool alertActive = false;

  uint32_t pendingEpoch = 0;  // applied in loop() so I2C stays on one task
};

Shared shared;
portMUX_TYPE sharedMux = portMUX_INITIALIZER_UNLOCKED;

enum class JobType : uint8_t { LogLine, AlertPost };
struct Job {
  JobType type;
  char text[JOB_TEXT_MAX];
};

QueueHandle_t jobQueue = nullptr;
uint32_t jobsDropped = 0;

bool mlxReady = false;
bool rtcReady = false;
bool sdReady = false;

uint32_t loopMaxGapUs = 0;
uint32_t loopMaxGapProbeUs = 0;  // reset after each probe, so publish gaps are visible
uint32_t loopPeriodUs = 0;
uint32_t lastLoopUs = 0;
uint32_t lastRampMs = 0;
uint32_t lastStateMs = 0;
uint32_t lastWifiAttemptMs = 0;
uint32_t lastSampleMs = 0;
uint32_t lastLogMs = 0;
int servoArmApplied = -1;
int servoGripApplied = -1;
bool alertLatched = false;
bool networkUp = false;
bool apMode = false;
bool serverStarted = false;
bool mdnsStarted = false;
bool mqttStarted = false;

// Resolved as <MDNS_HOST>.local, i.e. http://echo.local/ on the same LAN.
constexpr char MDNS_HOST[] = "echo";

bool credentialsSet() {
  return sizeof(ECHO_WIFI_SSID) > 1 && strcmp(ECHO_WIFI_SSID, "YOUR_WIFI_SSID") != 0;
}

Shared snapshot() {
  Shared copy;
  portENTER_CRITICAL(&sharedMux);
  copy = shared;
  portEXIT_CRITICAL(&sharedMux);
  return copy;
}

void writeMotor(uint8_t in1, uint8_t in2, uint8_t en, int percent) {
  const bool forward = percent >= 0;
  digitalWrite(in1, forward ? HIGH : LOW);
  digitalWrite(in2, forward ? LOW : HIGH);
  ledcWrite(en, (abs(percent) * PWM_MAX) / 100);
}

void driveMotors(const echo::Motors& motors) {
  writeMotor(PIN_IN1, PIN_IN2, PIN_ENA, motors.left);
  // The right gearbox is mounted mirrored, so IN3/IN4 are driven in reverse
  // order. Without this swap fwd makes the rover spin right and right makes it
  // drive forward.
  writeMotor(PIN_IN4, PIN_IN3, PIN_ENB, motors.right);
}

void writeServo(uint8_t pin, int deg, int maxDeg) {
  ledcWrite(pin, echo::servoDuty(echo::servoPulseUsSpan(deg, maxDeg), SERVO_MAX_DUTY));
}

// One commit path for both the legacy `move` commands and the analog drive.
void commitMotion(const echo::Motors& target, const char* name, int throttle, int steer,
                  bool probe, uint64_t rxUs, uint32_t parseUs, bool hardStop = false) {
  const uint32_t applyStart = micros();
  const uint32_t now = millis();
  char moveName[sizeof(shared.move)];
  snprintf(moveName, sizeof(moveName), "%s", name ? name : "stop");
  const int peak = abs(throttle) > abs(steer) ? abs(throttle) : abs(steer);
  const bool stopping = target.left == 0 && target.right == 0;

  portENTER_CRITICAL(&sharedMux);
  const bool wasMoving = shared.target.left != 0 || shared.target.right != 0;
  if (stopping && wasMoving && !hardStop && shared.coastUntil == 0 && shared.coastMs > 0) {
    // First stop after driving: hold the previous target for the glide window.
    shared.coastUntil = now + shared.coastMs;
  } else {
    // A repeated stop (STOP button or a second release) brakes at once.
    shared.coastUntil = 0;
    shared.target = target;
  }
  shared.throttle = throttle;
  shared.steer = steer;
  shared.speed = echo::clampPercent(peak);
  memcpy(shared.move, moveName, sizeof(moveName));
  shared.lastCommand = millis();
  shared.cmdCount++;
  if (probe) {
    shared.rxUs = rxUs;
    shared.parseUs = parseUs;
    shared.applyUs = micros() - applyStart;
    shared.applyDoneUs = esp_timer_get_time();
    shared.probeCmd = shared.cmdCount;
  }
  shared.dirty = true;
  portEXIT_CRITICAL(&sharedMux);
}

void applyCommand(const char* move, int speed, bool probe = false, uint64_t rxUs = 0,
                  uint32_t parseUs = 0, bool hardStop = false) {
  const int s = echo::clampPercent(speed);
  int throttle = 0;
  int steer = 0;
  if (move) {
    if (strcmp(move, "fwd") == 0) throttle = s;
    else if (strcmp(move, "back") == 0) throttle = -s;
    else if (strcmp(move, "left") == 0) steer = -s;
    else if (strcmp(move, "right") == 0) steer = s;
  }
  commitMotion(echo::mixMove(move, speed), move, throttle, steer, probe, rxUs, parseUs, hardStop);
}

// Analog stick: throttle drives the rover, steer shapes the turn using the
// persisted turnPct gain. Steering with no throttle pivots in place.
void applyDrive(int throttle, int steer, bool probe = false, uint64_t rxUs = 0,
                uint32_t parseUs = 0, bool hardStop = false) {
  const int t = echo::clampSigned100(throttle);
  const int s = echo::clampSigned100(steer);

  int turnPct;
  portENTER_CRITICAL(&sharedMux);
  turnPct = shared.turnPct;
  portEXIT_CRITICAL(&sharedMux);

  const char* name = "stop";
  if (t > 0) name = "fwd";
  else if (t < 0) name = "back";
  else if (s > 0) name = "right";
  else if (s < 0) name = "left";

  commitMotion(echo::mixDrive(t, s, turnPct), name, t, s, probe, rxUs, parseUs, hardStop);
}

void applyJointCommand(int arm, int grip) {
  portENTER_CRITICAL(&sharedMux);
  shared.arm = echo::clampArm(arm);
  shared.grip = echo::clampGrip(grip);
  shared.dirty = true;
  portEXIT_CRITICAL(&sharedMux);
}

void loadConfig() {
  prefs.begin("echo", true);
  const float threshold = prefs.getFloat("thr", THRESHOLD_C_DEFAULT);
  const uint32_t telemetryMs = prefs.getUInt("telMs", TELEMETRY_MS_DEFAULT);
  const uint32_t logMs = prefs.getUInt("logMs", LOG_MS_DEFAULT);
  const int turnPct = prefs.getInt("turn", TURN_PCT_DEFAULT);
  const int rampStep = prefs.getInt("rStep", RAMP_STEP_DEFAULT);
  const uint32_t rampMs = prefs.getUInt("rMs", RAMP_MS_DEFAULT);
  const int brakePct = prefs.getInt("brk", BRAKE_PCT_DEFAULT);
  const uint32_t coastMs = prefs.getUInt("coast", COAST_MS_DEFAULT);
  const int servoStep = prefs.getInt("sStep", SERVO_STEP_DEFAULT);
  const bool alertEnabled = prefs.getBool("alert", true);
  const String url = prefs.getString("url", ECHO_ALERT_URL);
  prefs.end();

  char urlBuf[ALERT_URL_MAX];
  snprintf(urlBuf, sizeof(urlBuf), "%s", url.c_str());

  portENTER_CRITICAL(&sharedMux);
  shared.thresholdC = threshold;
  shared.telemetryMs = telemetryMs < 250 ? 250 : telemetryMs;
  shared.logMs = logMs < 250 ? 250 : logMs;
  shared.turnPct = turnPct < 0 ? 0 : (turnPct > 200 ? 200 : turnPct);
  shared.rampStep = rampStep < 1 ? 1 : (rampStep > 100 ? 100 : rampStep);
  shared.rampMs = rampMs < 5 ? 5 : (rampMs > 200 ? 200 : rampMs);
  shared.brakePct = brakePct < 0 ? 0 : (brakePct > 100 ? 100 : brakePct);
  shared.coastMs = coastMs > COAST_MS_MAX ? COAST_MS_MAX : coastMs;
  shared.servoStep = servoStep < 1 ? 1 : (servoStep > SERVO_STEP_MAX ? SERVO_STEP_MAX : servoStep);
  shared.coastUntil = 0;
  shared.alertEnabled = alertEnabled;
  memcpy(shared.alertUrl, urlBuf, sizeof(urlBuf));
  portEXIT_CRITICAL(&sharedMux);
}

void saveConfig() {
  const Shared s = snapshot();
  prefs.begin("echo", false);
  prefs.putFloat("thr", s.thresholdC);
  prefs.putUInt("telMs", s.telemetryMs);
  prefs.putUInt("logMs", s.logMs);
  prefs.putInt("turn", s.turnPct);
  prefs.putInt("rStep", s.rampStep);
  prefs.putUInt("rMs", s.rampMs);
  prefs.putInt("brk", s.brakePct);
  prefs.putUInt("coast", s.coastMs);
  prefs.putInt("sStep", s.servoStep);
  prefs.putBool("alert", s.alertEnabled);
  prefs.putString("url", s.alertUrl);
  prefs.end();
}

// Config arrives on echo/config (retained), so the device picks up the last values
// as soon as it subscribes. NVS is written only when something actually changed.
void applyConfig(JsonVariantConst body) {
  const Shared cur = snapshot();

  float threshold = cur.thresholdC;
  uint32_t telemetryMs = cur.telemetryMs;
  uint32_t logMs = cur.logMs;
  int turnPct = cur.turnPct;
  int rampStep = cur.rampStep;
  uint32_t rampMs = cur.rampMs;
  int brakePct = cur.brakePct;
  uint32_t coastMs = cur.coastMs;
  int servoStep = cur.servoStep;
  bool alertEnabled = cur.alertEnabled;
  char url[ALERT_URL_MAX];
  snprintf(url, sizeof(url), "%s", cur.alertUrl);
  uint32_t epoch = 0;

  const JsonVariantConst thresholdJson = body["thresholdC"];
  const JsonVariantConst telemetryJson = body["telemetryMs"];
  const JsonVariantConst logJson = body["logMs"];
  const JsonVariantConst turnJson = body["turnPct"];
  const JsonVariantConst rampStepJson = body["rampStep"];
  const JsonVariantConst rampMsJson = body["rampMs"];
  const JsonVariantConst brakeJson = body["brakePct"];
  const JsonVariantConst coastJson = body["coastMs"];
  const JsonVariantConst servoStepJson = body["servoStep"];
  const JsonVariantConst alertJson = body["alertEnabled"];
  const JsonVariantConst urlJson = body["alertUrl"];
  const JsonVariantConst epochJson = body["epoch"];

  // is<float>/is<long long> accept any JSON number, so 50 and 50.5 both work and a
  // 32-bit epoch above INT32_MAX is not rejected.
  if (thresholdJson.is<float>()) threshold = thresholdJson.as<float>();
  if (telemetryJson.is<long long>()) telemetryMs = telemetryJson.as<uint32_t>();
  if (logJson.is<long long>()) logMs = logJson.as<uint32_t>();
  if (turnJson.is<long long>()) turnPct = turnJson.as<int>();
  if (rampStepJson.is<long long>()) rampStep = rampStepJson.as<int>();
  if (rampMsJson.is<long long>()) rampMs = rampMsJson.as<uint32_t>();
  if (brakeJson.is<long long>()) brakePct = brakeJson.as<int>();
  if (coastJson.is<long long>()) coastMs = coastJson.as<uint32_t>();
  if (servoStepJson.is<long long>()) servoStep = servoStepJson.as<int>();
  if (alertJson.is<bool>()) alertEnabled = alertJson.as<bool>();
  if (urlJson.is<const char*>()) snprintf(url, sizeof(url), "%s", urlJson.as<const char*>());
  // Refuse implausible epochs: 1.6e9 is 2020-09, anything less means a bad client.
  if (epochJson.is<long long>() && epochJson.as<uint32_t>() > 1600000000u) {
    epoch = epochJson.as<uint32_t>();
  }

  telemetryMs = telemetryMs < 250 ? 250 : telemetryMs;
  logMs = logMs < 250 ? 250 : logMs;
  turnPct = turnPct < 0 ? 0 : (turnPct > 200 ? 200 : turnPct);
  rampStep = rampStep < 1 ? 1 : (rampStep > 100 ? 100 : rampStep);
  rampMs = rampMs < 5 ? 5 : (rampMs > 200 ? 200 : rampMs);
  brakePct = brakePct < 0 ? 0 : (brakePct > 100 ? 100 : brakePct);
  coastMs = coastMs > COAST_MS_MAX ? COAST_MS_MAX : coastMs;
  servoStep = servoStep < 1 ? 1 : (servoStep > SERVO_STEP_MAX ? SERVO_STEP_MAX : servoStep);

  const bool changed = threshold != cur.thresholdC || telemetryMs != cur.telemetryMs ||
                       logMs != cur.logMs || turnPct != cur.turnPct ||
                       rampStep != cur.rampStep || rampMs != cur.rampMs ||
                       brakePct != cur.brakePct || coastMs != cur.coastMs ||
                       servoStep != cur.servoStep || alertEnabled != cur.alertEnabled ||
                       strcmp(url, cur.alertUrl) != 0;

  portENTER_CRITICAL(&sharedMux);
  shared.thresholdC = threshold;
  shared.telemetryMs = telemetryMs;
  shared.logMs = logMs;
  shared.turnPct = turnPct;
  shared.rampStep = rampStep;
  shared.rampMs = rampMs;
  shared.brakePct = brakePct;
  shared.coastMs = coastMs;
  shared.servoStep = servoStep;
  shared.alertEnabled = alertEnabled;
  memcpy(shared.alertUrl, url, sizeof(url));
  if (epoch) shared.pendingEpoch = epoch;
  portEXIT_CRITICAL(&sharedMux);

  if (changed) {
    saveConfig();
    Serial.printf("[cfg] threshold=%.1f telemetry=%lu log=%lu turn=%d rStep=%d rMs=%lu brk=%d coast=%lu servoStep=%d alert=%d\n",
                  threshold, static_cast<unsigned long>(telemetryMs),
                  static_cast<unsigned long>(logMs), turnPct, rampStep,
                  static_cast<unsigned long>(rampMs), brakePct,
                  static_cast<unsigned long>(coastMs), servoStep, alertEnabled ? 1 : 0);
  }
}

String statusJson() {
  const Shared state = snapshot();
  const uint32_t now = millis();

  JsonDocument doc;
  doc["uptimeMs"] = now;
  doc["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  doc["ip"] = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  doc["mdns"] = mdnsStarted ? String(MDNS_HOST) + ".local" : "";
  doc["mqtt"] = state.mqttConnected;
  doc["heap"] = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  doc["loopHz"] = loopPeriodUs ? 1000000.0f / loopPeriodUs : 0.0f;
  doc["loopMaxGapMs"] = loopMaxGapUs / 1000.0f;
  doc["cmdCount"] = state.cmdCount;
  doc["left"] = state.actual.left;
  doc["right"] = state.actual.right;
  doc["speed"] = state.speed;
  doc["throttle"] = state.throttle;
  doc["steer"] = state.steer;
  doc["turnPct"] = state.turnPct;
  doc["rampStep"] = state.rampStep;
  doc["rampMs"] = state.rampMs;
  doc["brakePct"] = state.brakePct;
  doc["coastMs"] = state.coastMs;
  doc["coasting"] = state.coastUntil != 0;
  doc["move"] = state.move;
  doc["arm"] = state.arm;
  doc["grip"] = state.grip;
  doc["servoStep"] = state.servoStep;
  doc["sdOk"] = state.sdOk;
  doc["i2cOk"] = state.i2cOk;
  doc["logLines"] = state.logLines;
  doc["lastCmdAgeMs"] = state.cmdCount ? now - state.lastCommand : 0;
  doc["assets"] = SVELTEESP32_COUNT;
  doc["assetBytes"] = SVELTEESP32_SIZE_GZIP;

  String out;
  serializeJson(doc, out);
  return out;
}

void handleCommand(JsonVariantConst body, bool probe = false, uint64_t rxUs = 0,
                   uint32_t parseUs = 0) {
  // ARM/GRIP-only messages omit `move`, so they must not stop the motors as a side effect.
  // `brake:true` is the STOP path: it skips the inertia glide and zeroes the target.
  const bool hardStop = body["brake"] | false;
  if (!body["throttle"].isNull() || !body["steer"].isNull()) {
    const Shared cur = snapshot();
    applyDrive(body["throttle"] | cur.throttle, body["steer"] | cur.steer, probe, rxUs,
               parseUs, hardStop);
  } else if (!body["move"].isNull() || !body["speed"].isNull()) {
    applyCommand(body["move"] | "stop", body["speed"] | 60, probe, rxUs, parseUs, hardStop);
  }
  if (!body["arm"].isNull() || !body["grip"].isNull()) {
    const Shared cur = snapshot();
    applyJointCommand(body["arm"] | cur.arm, body["grip"] | cur.grip);
  }
}

esp_err_t sendJson(PsychicResponse* response, const String& json, int code = 200) {
  response->setCode(code);
  response->setContentType("application/json");
  response->addHeader("Cache-Control", "no-store");
  response->setContent(reinterpret_cast<const uint8_t*>(json.c_str()), json.length());
  return response->send();
}

esp_err_t onStatus(PsychicRequest*, PsychicResponse* response) { return sendJson(response, statusJson()); }

esp_err_t onCommand(PsychicRequest* request, PsychicResponse* response) {
  const uint32_t startedUs = micros();
  JsonDocument doc;
  if (deserializeJson(doc, request->body()) != DeserializationError::Ok) {
    return sendJson(response, "{\"error\":\"invalid json\"}", 400);
  }

  handleCommand(doc.as<JsonVariantConst>());

  JsonDocument reply;
  reply["ok"] = true;
  reply["serverUs"] = micros() - startedUs;
  String out;
  serializeJson(reply, out);
  return sendJson(response, out);
}

// ---- background worker ----------------------------------------------------
// SD appends and the TLS alert POST block for tens to hundreds of milliseconds, so
// they run here. loop() only pushes onto the queue, which never blocks.

void enqueue(JobType type, const char* text) {
  if (!jobQueue) return;
  Job job;
  job.type = type;
  snprintf(job.text, sizeof(job.text), "%s", text);
  if (xQueueSend(jobQueue, &job, 0) != pdTRUE) {
    jobsDropped++;
    Serial.printf("[worker] queue full, dropped %lu\n", static_cast<unsigned long>(jobsDropped));
  }
}

void writeLogLine(const char* line) {
  if (!sdReady) return;
  File file = SD.open(LOG_PATH, FILE_APPEND);
  if (!file) {
    Serial.println("[sd] open failed, logging disabled");
    sdReady = false;
    portENTER_CRITICAL(&sharedMux);
    shared.sdOk = false;
    portEXIT_CRITICAL(&sharedMux);
    return;
  }
  if (file.size() == 0) file.println(LOG_HEADER);
  file.println(line);
  file.close();

  portENTER_CRITICAL(&sharedMux);
  shared.logLines++;
  portEXIT_CRITICAL(&sharedMux);
}

void postAlert(const char* body) {
  if (WiFi.status() != WL_CONNECTED) return;
  if (heap_caps_get_free_size(MALLOC_CAP_8BIT) < ALERT_MIN_FREE_HEAP) {
    Serial.println("[alert] skipped: low heap");
    return;
  }

  char url[ALERT_URL_MAX];
  portENTER_CRITICAL(&sharedMux);
  memcpy(url, shared.alertUrl, sizeof(url));
  portEXIT_CRITICAL(&sharedMux);

  // No pinned CA: the Firebase endpoint is Google-managed and its chain rotates.
  // Accepted trade-off, documented in README; pin a CA if the endpoint is fixed.
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(4000);
  http.setTimeout(6000);
  if (!http.begin(client, url)) {
    Serial.println("[alert] bad url");
    return;
  }
  http.addHeader("Content-Type", "application/json");
  const int code =
      http.PATCH(reinterpret_cast<uint8_t*>(const_cast<char*>(body)), strlen(body));
  Serial.printf("[alert] PATCH -> %d\n", code);
  http.end();
}

void workerTask(void*) {
  Job job;
  for (;;) {
    if (xQueueReceive(jobQueue, &job, portMAX_DELAY) != pdTRUE) continue;
    if (job.type == JobType::LogLine) {
      writeLogLine(job.text);
    } else {
      postAlert(job.text);
    }
  }
}

// ---- telemetry ------------------------------------------------------------

void putFloat(JsonDocument& doc, const char* key, float value) {
  if (isnan(value)) {
    doc[key] = nullptr;
  } else {
    doc[key] = value;
  }
}

void publishTelemetry() {
  if (!mqtt.connected()) return;
  const Shared s = snapshot();

  JsonDocument doc;
  putFloat(doc, "tObj", s.tObj);
  putFloat(doc, "tAmb", s.tAmb);
  doc["rtc"] = s.rtcIso[0] ? s.rtcIso : nullptr;
  doc["rtcOk"] = s.rtcOk;
  doc["i2cOk"] = s.i2cOk;
  doc["sdOk"] = s.sdOk;
  doc["logLines"] = s.logLines;
  doc["alert"] = s.alertActive;
  doc["thresholdC"] = s.thresholdC;
  doc["alertEnabled"] = s.alertEnabled;
  doc["arm"] = s.arm;
  doc["grip"] = s.grip;
  doc["telemetryMs"] = s.telemetryMs;
  doc["logMs"] = s.logMs;
  doc["turnPct"] = s.turnPct;
  doc["rampStep"] = s.rampStep;
  doc["rampMs"] = s.rampMs;
  doc["brakePct"] = s.brakePct;
  doc["coastMs"] = s.coastMs;
  doc["servoStep"] = s.servoStep;
  doc["alertUrl"] = s.alertUrl;
  doc["heap"] = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  doc["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  doc["drops"] = jobsDropped;

  String out;
  serializeJson(doc, out);
  mqtt.publish(TOPIC_TELEMETRY, 0, false, out.c_str(), 0, false);
}

void buildAlertBody(char* out, size_t size, const Shared& s) {
  JsonDocument doc;
  doc["device"] = "echo";
  doc["team"] = ECHO_TEAM;
  doc["alert"] = true;
  putFloat(doc, "temperature", s.tObj);
  putFloat(doc, "ambient", s.tAmb);
  doc["threshold"] = s.thresholdC;
  if (s.rtcIso[0]) doc["rtc"] = s.rtcIso;
  doc["uptimeMs"] = millis();
  serializeJson(doc, out, size);
}

void raiseAlert(const Shared& s) {
  JsonDocument doc;
  doc["device"] = "echo";
  putFloat(doc, "temperature", s.tObj);
  putFloat(doc, "ambient", s.tAmb);
  doc["threshold"] = s.thresholdC;
  if (s.rtcIso[0]) doc["rtc"] = s.rtcIso;
  doc["uptimeMs"] = millis();
  String out;
  serializeJson(doc, out);
  mqtt.publish(TOPIC_ALERT, 1, false, out.c_str(), 0, false);

  char body[JOB_TEXT_MAX];
  buildAlertBody(body, sizeof(body), s);
  enqueue(JobType::AlertPost, body);
}

void publishState() {
  if (!mqtt.connected()) return;
  const uint64_t entryUs = esp_timer_get_time();
  const uint32_t statusStart = micros();
  const String json = statusJson();
  const uint32_t statusUs = micros() - statusStart;

  uint32_t probeCmd;
  portENTER_CRITICAL(&sharedMux);
  probeCmd = shared.probeCmd;
  portEXIT_CRITICAL(&sharedMux);

  // async=false: the default enqueue path adds a measurable outbox delay on this stack.
  const uint32_t pubStart = micros();
  const int pubRet = mqtt.publish(TOPIC_STATE, 0, true, json.c_str(), 0, false);
  const uint32_t pubUs = micros() - pubStart;

  if (!probeCmd) return;

  uint64_t rxUs, applyDoneUs;
  uint32_t parseUs, applyUs;
  portENTER_CRITICAL(&sharedMux);
  rxUs = shared.rxUs;
  applyDoneUs = shared.applyDoneUs;
  parseUs = shared.parseUs;
  applyUs = shared.applyUs;
  shared.probeCmd = 0;
  portEXIT_CRITICAL(&sharedMux);

  JsonDocument doc;
  doc["cmdCount"] = probeCmd;
  doc["rxUs"] = rxUs;
  doc["parseUs"] = parseUs;
  doc["applyUs"] = applyUs;
  doc["loopWaitUs"] = entryUs > applyDoneUs ? entryUs - applyDoneUs : 0;
  doc["statusUs"] = statusUs;
  doc["pubUs"] = pubUs;
  doc["pubRet"] = pubRet;
  doc["loopGapUs"] = loopMaxGapProbeUs;
  doc["heap"] = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  doc["rssi"] = WiFi.RSSI();
  String out;
  serializeJson(doc, out);
  mqtt.publish(TOPIC_PROBE, 0, false, out.c_str(), 0, false);
  loopMaxGapProbeUs = 0;
}

// ---- network --------------------------------------------------------------

void startWifi() {
  const uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED || now - lastWifiAttemptMs < WIFI_RETRY_MS) return;
  lastWifiAttemptMs = now;
  WiFi.disconnect();
  WiFi.begin(ECHO_WIFI_SSID, ECHO_WIFI_PASS);
  Serial.printf("[wifi] connecting to %s\n", ECHO_WIFI_SSID);
}

// The server refuses to start without a connected netif, so this runs from loop().
void startServerOnce() {
  if (serverStarted) return;
  if (WiFi.status() != WL_CONNECTED && !apMode) return;

  if (server.begin() != ESP_OK) {
    Serial.println("[http] server start failed, retrying");
    return;
  }
  initSvelteStaticFiles(&server);  // registers the embedded UI from svelteesp32.h
  serverStarted = true;

  if (!mdnsStarted) {
    MDNS.setInstanceName("ECHO Rover");
    mdnsStarted = MDNS.begin(MDNS_HOST);
    if (mdnsStarted) {
      MDNS.addService("http", "tcp", 80);
      Serial.printf("[mdns] http://%s.local/\n", MDNS_HOST);
    } else {
      Serial.println("[mdns] responder start failed, retrying");
    }
  }

  const String ip = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  Serial.printf("[http] http://%s/ (%s)\n", ip.c_str(), apMode ? "setup AP" : "LAN");
}

void attachMqtt() {
  // Start once: the client reconnects itself, and connect() re-registers handlers.
  if (!MQTT_ENABLED || mqttStarted) return;
  mqttStarted = true;

  static char uri[96];
  snprintf(uri, sizeof(uri), "mqtts://%s:8883", MQTT_HOST);

  mqtt.setServer(uri)
      .setCACert(EMQX_CA_CERT)
      .setCredentials(ECHO_MQTT_USER, ECHO_MQTT_PASS)
      .setKeepAlive(30)
      .setAutoReconnect(true)
      .setWill(TOPIC_AVAILABILITY, 1, true, "offline")
      .onConnect([](bool) {
        portENTER_CRITICAL(&sharedMux);
        shared.mqttConnected = true;
        portEXIT_CRITICAL(&sharedMux);
        Serial.println("[mqtt] connected");
        mqtt.publish(TOPIC_AVAILABILITY, 1, true, "online");
      })
      .onDisconnect([](bool) {
        portENTER_CRITICAL(&sharedMux);
        shared.mqttConnected = false;
        portEXIT_CRITICAL(&sharedMux);
      })
      .onError([](esp_mqtt_error_codes_t error) {
        Serial.printf("[mqtt] error type=%d code=%d\n", error.error_type, error.connect_return_code);
      })
      .onTopic(TOPIC_CMD, 1, [](char*, char* payload, int, int, bool) {
        const uint64_t rxUs = esp_timer_get_time();
        const uint32_t parseStart = micros();
        JsonDocument doc;
        const DeserializationError error = deserializeJson(doc, payload);
        const uint32_t parseUs = micros() - parseStart;
        if (error != DeserializationError::Ok) return;
        handleCommand(doc.as<JsonVariantConst>(), doc["probe"] | false, rxUs, parseUs);
      })
      .onTopic(TOPIC_CONFIG, 1, [](char*, char* payload, int, int, bool) {
        JsonDocument doc;
        if (deserializeJson(doc, payload) != DeserializationError::Ok) return;
        applyConfig(doc.as<JsonVariantConst>());
      });

  mqtt.connect();
}

void serviceNetwork() {
  if (!credentialsSet()) return;  // setup AP was raised once in setup()

  startWifi();
  if (WiFi.status() == WL_CONNECTED) {
    if (!networkUp) Serial.printf("[wifi] connected ip=%s\n", WiFi.localIP().toString().c_str());
    networkUp = true;
    attachMqtt();
  }
}

// ---- periodic work --------------------------------------------------------

void ramp() {
  const uint32_t now = millis();

  int step;
  int brake;
  uint32_t interval;
  portENTER_CRITICAL(&sharedMux);
  step = shared.rampStep;
  brake = shared.brakePct;
  interval = shared.rampMs;
  portEXIT_CRITICAL(&sharedMux);

  if (now - lastRampMs < interval) return;
  lastRampMs = now;

  echo::Motors next;
  bool changed = false;
  portENTER_CRITICAL(&sharedMux);
  if (shared.coastUntil != 0 && static_cast<int32_t>(now - shared.coastUntil) >= 0) {
    shared.target = {0, 0};
    shared.coastUntil = 0;
    memcpy(shared.move, "stop", 5);
    shared.dirty = true;
  }
  const int leftStep = echo::decelStep(shared.actual.left, shared.target.left, step, brake);
  const int rightStep = echo::decelStep(shared.actual.right, shared.target.right, step, brake);
  next.left = echo::stepToward(shared.actual.left, shared.target.left, leftStep);
  next.right = echo::stepToward(shared.actual.right, shared.target.right, rightStep);
  if (next.left != shared.actual.left || next.right != shared.actual.right) {
    shared.actual = next;
    changed = true;
  }
  portEXIT_CRITICAL(&sharedMux);

  if (changed) driveMotors(next);
}

void safetyStop() {
  portENTER_CRITICAL(&sharedMux);
  const bool moving = shared.target.left != 0 || shared.target.right != 0;
  if (moving && echo::commandExpired(millis(), shared.lastCommand, CMD_TIMEOUT_MS)) {
    shared.target = {0, 0};
    shared.coastUntil = 0;  // fail-safe: no glide after a lost link
    memcpy(shared.move, "stop", 5);
    shared.dirty = true;  // act once: target is already zero on the next pass
  }
  portEXIT_CRITICAL(&sharedMux);
}

void serviceServos() {
  int arm, grip;
  portENTER_CRITICAL(&sharedMux);
  arm = shared.arm;
  grip = shared.grip;
  portEXIT_CRITICAL(&sharedMux);

  if (arm != servoArmApplied) {
    writeServo(PIN_SERVO_ARM, arm, echo::ARM_MAX_DEG);
    servoArmApplied = arm;
  }
  if (grip != servoGripApplied) {
    writeServo(PIN_SERVO_GRIP, grip, echo::GRIP_MAX_DEG);
    servoGripApplied = grip;
  }
}

// The DS3231 write goes through loop() so all I2C traffic stays on one task.
void serviceClock() {
  uint32_t epoch;
  portENTER_CRITICAL(&sharedMux);
  epoch = shared.pendingEpoch;
  shared.pendingEpoch = 0;
  portEXIT_CRITICAL(&sharedMux);

  if (!epoch) return;
  if (!rtcReady) {
    Serial.println("[rtc] not present, clock not set");
    return;
  }
  rtc.adjust(DateTime(epoch));
  Serial.printf("[rtc] set to %lu\n", static_cast<unsigned long>(epoch));
}

void serviceSensors() {
  const Shared cfg = snapshot();
  const uint32_t now = millis();
  if (now - lastSampleMs < cfg.telemetryMs) return;
  lastSampleMs = now;

  float tObj = NAN;
  float tAmb = NAN;
  bool i2cOk = mlxReady;
  if (mlxReady) {
    tObj = mlx.readObjectTempC();
    tAmb = mlx.readAmbientTempC();
    if (isnan(tObj) || isnan(tAmb)) {
      tObj = NAN;
      tAmb = NAN;
      i2cOk = false;
    }
  }

  char rtcIso[24] = "";
  bool rtcOk = false;
  if (rtcReady) {
    const DateTime dt = rtc.now();
    if (dt.year() >= 2020) {
      snprintf(rtcIso, sizeof(rtcIso), "%04d-%02d-%02dT%02d:%02d:%02d", dt.year(), dt.month(),
               dt.day(), dt.hour(), dt.minute(), dt.second());
      rtcOk = true;
    }
  }

  const bool alert = !isnan(tObj) &&
                     echo::crossedThreshold(tObj, cfg.thresholdC, THRESHOLD_HYSTERESIS_C, alertLatched);

  portENTER_CRITICAL(&sharedMux);
  shared.tObj = tObj;
  shared.tAmb = tAmb;
  memcpy(shared.rtcIso, rtcIso, sizeof(rtcIso));
  shared.rtcOk = rtcOk;
  shared.i2cOk = i2cOk;
  shared.alertActive = alertLatched;
  portEXIT_CRITICAL(&sharedMux);

  if (alert && cfg.alertEnabled) {
    Serial.printf("[alert] %.2f C >= %.2f C\n", tObj, cfg.thresholdC);
    raiseAlert(snapshot());
  }

  if (sdReady && now - lastLogMs >= cfg.logMs) {
    lastLogMs = now;
    char line[JOB_TEXT_MAX];
    snprintf(line, sizeof(line), "%lu,%s,%.2f,%.2f,%s,%d,%d,%d,%d",
             static_cast<unsigned long>(now), rtcOk ? rtcIso : "", tObj, tAmb, cfg.move,
             cfg.speed, cfg.arm, cfg.grip, alertLatched ? 1 : 0);
    enqueue(JobType::LogLine, line);
  }

  publishTelemetry();
}

}  // namespace

void setup() {
  Serial.begin(115200);

  for (uint8_t pin : {PIN_IN1, PIN_IN2, PIN_IN3, PIN_IN4}) pinMode(pin, OUTPUT);
  ledcAttach(PIN_ENA, PWM_HZ, PWM_BITS);
  ledcAttach(PIN_ENB, PWM_HZ, PWM_BITS);
  driveMotors({0, 0});

  // Servos share the LEDC peripheral with the motors but need their own 50 Hz timer.
  ledcAttach(PIN_SERVO_ARM, SERVO_HZ, SERVO_BITS);
  ledcAttach(PIN_SERVO_GRIP, SERVO_HZ, SERVO_BITS);
  writeServo(PIN_SERVO_ARM, shared.arm, echo::ARM_MAX_DEG);
  writeServo(PIN_SERVO_GRIP, shared.grip, echo::GRIP_MAX_DEG);
  servoArmApplied = shared.arm;
  servoGripApplied = shared.grip;

  loadConfig();

  Wire.begin(PIN_SDA, PIN_SCL);
  mlxReady = mlx.begin();
  rtcReady = rtc.begin();
  // OSF means the coin cell lost power. Restore from the build timestamp so the
  // clock is usable straight away; the dashboard can send an exact epoch later.
  if (rtcReady && (rtc.lostPower() || rtc.now().year() < 2020)) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    Serial.println("[rtc] clock was unset, restored from build time");
  }
  Serial.printf("[i2c] mlx90614=%d ds3231=%d\n", mlxReady ? 1 : 0, rtcReady ? 1 : 0);

  SPI.begin(PIN_SD_SCK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
  sdReady = SD.begin(PIN_SD_CS, SPI, 4000000);
  Serial.printf("[sd] card=%d\n", sdReady ? 1 : 0);
  portENTER_CRITICAL(&sharedMux);
  shared.sdOk = sdReady;
  portEXIT_CRITICAL(&sharedMux);

  jobQueue = xQueueCreate(LOG_QUEUE_DEPTH, sizeof(Job));
  // 12 kB: the mbedTLS handshake in postAlert needs real stack headroom.
  xTaskCreatePinnedToCore(workerTask, "echo-worker", 12288, nullptr, 1, nullptr, 0);

  // WiFi mode is fixed at boot: switching STA<->AP at runtime blocks the loop task.
  if (credentialsSet()) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.setSleep(false);  // modem sleep adds 100-500 ms per packet; measured p50 was ~1 s
  } else {
    apMode = true;
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, ECHO_AP_PASS);
    networkUp = true;
    Serial.printf("[wifi] no credentials, setup AP \"%s\" pass \"%s\"\n", AP_SSID, ECHO_AP_PASS);
  }

  lastLoopUs = micros();

  // Routes are registered up front; PsychicHttp only binds the socket in begin().
  server.on("/api/status", HTTP_GET, onStatus);
  server.on("/api/cmd", HTTP_POST, onCommand);
}

void loop() {
  const uint32_t nowUs = micros();
  const uint32_t gapUs = nowUs - lastLoopUs;
  lastLoopUs = nowUs;
  loopPeriodUs = loopPeriodUs ? (loopPeriodUs * 7 + gapUs) / 8 : gapUs;  // smoothed period
  if (gapUs > loopMaxGapUs) loopMaxGapUs = gapUs;
  if (gapUs > loopMaxGapProbeUs) loopMaxGapProbeUs = gapUs;

  serviceNetwork();
  startServerOnce();
  serviceClock();
  safetyStop();
  ramp();
  serviceServos();
  serviceSensors();

  const uint32_t now = millis();
  bool dirty;
  portENTER_CRITICAL(&sharedMux);
  dirty = shared.dirty;
  shared.dirty = false;
  portEXIT_CRITICAL(&sharedMux);

  if (dirty || now - lastStateMs >= STATE_HEARTBEAT_MS) {
    lastStateMs = now;
    publishState();
  }
}
