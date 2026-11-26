#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <PsychicHttp.h>
#include <PsychicMqttClient.h>
#include <WiFi.h>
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

namespace {

// L298N wiring from the reference pin map.
constexpr uint8_t PIN_IN1 = 27;
constexpr uint8_t PIN_IN2 = 26;
constexpr uint8_t PIN_IN3 = 25;
constexpr uint8_t PIN_IN4 = 33;
constexpr uint8_t PIN_ENA = 14;
constexpr uint8_t PIN_ENB = 12;

constexpr uint32_t PWM_HZ = 20000;
constexpr uint8_t PWM_BITS = 8;
constexpr int PWM_MAX = 255;

constexpr uint32_t CMD_TIMEOUT_MS = 1200;   // hold-to-drive: stop when commands stop
constexpr uint32_t RAMP_STEP = 25;          // percent per ramp tick
constexpr uint32_t RAMP_INTERVAL_MS = 15;
constexpr uint32_t STATE_HEARTBEAT_MS = 5000;
constexpr uint32_t WIFI_RETRY_MS = 5000;

constexpr const char* MQTT_HOST = "z16bf613.ala.asia-southeast1.emqxsl.com";
constexpr const char* TOPIC_CMD = "echo/cmd";
constexpr const char* TOPIC_STATE = "echo/state";
constexpr const char* TOPIC_PROBE = "echo/probe";
constexpr const char* TOPIC_AVAILABILITY = "echo/availability";
constexpr const char* AP_SSID = "echo-setup";

constexpr bool MQTT_ENABLED = sizeof(ECHO_MQTT_PASS) > 1;

PsychicHttpServer server(80);
PsychicMqttClient mqtt;

struct Shared {
  echo::Motors target;
  echo::Motors actual;
  char move[8] = "stop";
  int speed = 60;
  uint32_t lastCommand = 0;
  uint32_t cmdCount = 0;
  uint64_t rxUs = 0;        // esp_timer at MQTT callback entry
  uint64_t applyDoneUs = 0;
  uint32_t parseUs = 0;
  uint32_t applyUs = 0;
  uint32_t probeCmd = 0;    // nonzero: emit echo/probe after the next state
  bool dirty = false;
  bool mqttConnected = false;
};

Shared shared;
portMUX_TYPE sharedMux = portMUX_INITIALIZER_UNLOCKED;

uint32_t loopMaxGapUs = 0;
uint32_t loopMaxGapProbeUs = 0;  // reset after each probe, so publish gaps are visible
uint32_t loopPeriodUs = 0;
uint32_t lastLoopUs = 0;
uint32_t lastRampMs = 0;
uint32_t lastStateMs = 0;
uint32_t lastWifiAttemptMs = 0;
bool networkUp = false;
bool apMode = false;
bool serverStarted = false;
bool mdnsStarted = false;
bool mqttStarted = false;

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
  writeMotor(PIN_IN3, PIN_IN4, PIN_ENB, motors.right);
}

void applyCommand(const char* move, int speed, bool probe = false, uint64_t rxUs = 0,
                  uint32_t parseUs = 0) {
  const uint32_t applyStart = micros();
  const echo::Motors target = echo::mixMove(move, speed);
  char name[sizeof(shared.move)];
  snprintf(name, sizeof(name), "%s", move ? move : "stop");

  portENTER_CRITICAL(&sharedMux);
  shared.target = target;
  shared.speed = echo::clampPercent(speed);
  memcpy(shared.move, name, sizeof(name));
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

String statusJson() {
  const Shared state = snapshot();
  const uint32_t now = millis();

  JsonDocument doc;
  doc["uptimeMs"] = now;
  doc["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  doc["ip"] = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  doc["mqtt"] = state.mqttConnected;
  doc["heap"] = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  doc["loopHz"] = loopPeriodUs ? 1000000.0f / loopPeriodUs : 0.0f;
  doc["loopMaxGapMs"] = loopMaxGapUs / 1000.0f;
  doc["cmdCount"] = state.cmdCount;
  doc["left"] = state.actual.left;
  doc["right"] = state.actual.right;
  doc["speed"] = state.speed;
  doc["move"] = state.move;
  doc["lastCmdAgeMs"] = state.cmdCount ? now - state.lastCommand : 0;
  doc["assets"] = SVELTEESP32_COUNT;
  doc["assetBytes"] = SVELTEESP32_SIZE_GZIP;

  String out;
  serializeJson(doc, out);
  return out;
}

void handleCommand(JsonVariantConst body, bool probe = false, uint64_t rxUs = 0,
                   uint32_t parseUs = 0) {
  applyCommand(body["move"] | "stop", body["speed"] | 60, probe, rxUs, parseUs);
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
    mdnsStarted = MDNS.begin("echo");
    if (mdnsStarted) MDNS.addService("http", "tcp", 80);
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
      });

  mqtt.connect();
}

void ramp() {
  const uint32_t now = millis();
  if (now - lastRampMs < RAMP_INTERVAL_MS) return;
  lastRampMs = now;

  echo::Motors next;
  bool changed = false;
  portENTER_CRITICAL(&sharedMux);
  next.left = echo::stepToward(shared.actual.left, shared.target.left, static_cast<int>(RAMP_STEP));
  next.right = echo::stepToward(shared.actual.right, shared.target.right, static_cast<int>(RAMP_STEP));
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
    memcpy(shared.move, "stop", 5);
    shared.dirty = true;  // act once: target is already zero on the next pass
  }
  portEXIT_CRITICAL(&sharedMux);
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

}  // namespace

void setup() {
  Serial.begin(115200);

  for (uint8_t pin : {PIN_IN1, PIN_IN2, PIN_IN3, PIN_IN4}) pinMode(pin, OUTPUT);
  ledcAttach(PIN_ENA, PWM_HZ, PWM_BITS);
  ledcAttach(PIN_ENB, PWM_HZ, PWM_BITS);
  driveMotors({0, 0});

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
  safetyStop();
  ramp();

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
