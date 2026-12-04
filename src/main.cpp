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
  #define ECHO_AP_PASS ""
#endif

// Hidden APs answer directed probes only, so the channel must be pinned. 0 keeps
// the default all-channel scan.
#ifndef ECHO_WIFI_CHANNEL
  #define ECHO_WIFI_CHANNEL 0
#endif

// Firebase Realtime Database node for threshold alerts. PATCH merges into the node,
// so the record survives without rewriting siblings. Editable at runtime via echo/config.
#ifndef ECHO_ALERT_URL
  #define ECHO_ALERT_URL \
    "https://garudaoperationiot-default-rtdb.asia-southeast1.firebasedatabase.app/missions/team07.json"
#endif
#ifndef ECHO_TEAM
  #define ECHO_TEAM "team07"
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

// Motor PWM defaults. Clock, resolution and duty ceiling are adjustable at runtime
// from the Setup panel; servicePwm() reprograms the LEDC timer when they change.
constexpr uint32_t PWM_HZ = 20000;
constexpr uint8_t PWM_BITS = 8;
constexpr uint32_t MOTOR_HZ_MIN = 1000;
constexpr uint32_t MOTOR_HZ_MAX = 40000;
constexpr uint8_t MOTOR_BITS_MIN = 8;
constexpr uint8_t MOTOR_BITS_MAX = 14;
constexpr int MOTOR_DUTY_MIN = 1;

// 50 Hz with 16-bit duty: 20000 us period maps to 65535 counts.
constexpr uint32_t SERVO_HZ = 50;
constexpr uint32_t SERVO_HZ_MIN = 50;
constexpr uint32_t SERVO_HZ_MAX = 400;
constexpr uint8_t SERVO_BITS = 16;
constexpr uint32_t SERVO_MAX_DUTY = (1u << SERVO_BITS) - 1u;

// The arm is reported to Firebase each time its angle crosses one of these buckets.
constexpr int REPORT_BUCKET_DEG = 45;

constexpr uint32_t CMD_TIMEOUT_MS_DEFAULT = 1200;  // hold-to-drive: stop when commands stop
constexpr uint32_t CMD_TIMEOUT_MS_MIN = 400;
constexpr uint32_t CMD_TIMEOUT_MS_MAX = 5000;
// Acceleration is measured in PWM counts, the unit the driver actually sees: the
// ramp adds `step` counts every `ms` while a command is active, so 5 per 50 ms
// climbs the 8-bit range from 0 to the target in steps the wheels can follow.
constexpr int RAMP_STEP_PWM_DEFAULT = 5;    // PWM counts per ramp tick (8-bit scale)
constexpr int RAMP_STEP_PWM_MAX = 255;
constexpr uint32_t RAMP_MS_DEFAULT = 50;    // ms between ramp ticks
constexpr uint32_t RAMP_MS_MIN = 5;
constexpr uint32_t RAMP_MS_MAX = 200;
constexpr int BRAKE_PCT_DEFAULT = 60;       // counter-drive strength of the active brake
constexpr uint32_t BRAKE_MS_DEFAULT = 90;   // how long the counter-drive lasts
constexpr uint32_t BRAKE_MS_MAX = 500;
constexpr uint32_t COAST_MS_DEFAULT = 150;  // glide kept after an explicit release
constexpr uint32_t COAST_MS_MAX = 800;
constexpr uint32_t STATE_HEARTBEAT_MS = 5000;
// A sweep takes 2-4 s; past this the UI is told the scan failed instead of spinning.
constexpr uint32_t WIFI_SCAN_BUDGET_MS = 12000;

constexpr float THRESHOLD_C_DEFAULT = 45.0f;
constexpr float THRESHOLD_HYSTERESIS_C = 2.0f;
constexpr uint32_t TELEMETRY_MS_DEFAULT = 2000;
constexpr uint32_t LOG_MS_DEFAULT = 1000;
constexpr int TURN_PCT_DEFAULT = 60;  // inner wheel as a signed percent of the outer one
constexpr uint32_t ALERT_COOLDOWN_MS_DEFAULT = 30000;
constexpr uint32_t ALERT_COOLDOWN_MS_MAX = 600000;

// Joint tuning. The dashboard steps ARM/GRIP itself; the device stores the values
// and clamps every command, so the settings survive a reload or another phone.
constexpr int JOINT_STEP_DEFAULT = 5;   // degrees per hold tick
constexpr int JOINT_STEP_MAX = 90;
constexpr uint32_t JOINT_TICK_MS_DEFAULT = 50;
constexpr uint32_t JOINT_TICK_MS_MAX = 500;
constexpr uint32_t JOINT_INTERP_MS_DEFAULT = 20;  // ms per degree; 0 jumps the whole step
constexpr uint32_t JOINT_INTERP_MS_MAX = 200;
constexpr uint32_t KEEPALIVE_MS_DEFAULT = 200;   // dashboard republish while held
constexpr uint32_t KEEPALIVE_MS_MAX = 1000;

// GRIP's linkage reaches its stop far below 2500 us, so it carries its own span.
// 1300 us at 70 degrees is where the claw closed before; spreading 0-70 over
// 500-2500 us is what pushed it past the mechanical stop.
constexpr int GRIP_MAX_DEG_DEFAULT = 30;  // operating limit; the hard ceiling stays 70
constexpr int ARM_MIN_US_DEFAULT = 500;
constexpr int ARM_MAX_US_DEFAULT = 2500;
constexpr int GRIP_MIN_US_DEFAULT = 500;
constexpr int GRIP_MAX_US_DEFAULT = 1300;
constexpr int SERVO_TRIM_MIN = 300;
constexpr int SERVO_TRIM_MAX = 2700;

constexpr uint32_t STA_REBOOT_SEC_DEFAULT = 90;
constexpr uint32_t STA_REBOOT_SEC_MAX = 3600;
constexpr size_t AP_SSID_MAX = 32;
constexpr size_t AP_PASS_MAX = 64;
constexpr size_t WIFI_SSID_MAX = 33;
constexpr size_t WIFI_PASS_MAX = 65;
constexpr uint32_t WIFI_CONNECT_WAIT_MS = 10000;  // boot-time STA attempt, inside setup()
constexpr uint32_t WIFI_RETRY_MS = 5000;          // gap between saved-network attempts

constexpr size_t JOB_TEXT_MAX = 224;
constexpr size_t LOG_QUEUE_DEPTH = 8;
// A second TLS session does not fit next to the live MQTT one. Measured with the MQTT
// session up: 46,820 B free, and the handshake died inside the certificate chain
// ("X509 - Allocation of memory failed"), so the request never reached the server. Each
// session holds two ~16 kB record buffers of its own. This floor therefore sits above
// the heap a running MQTT session leaves, and postAlert returns at once instead of
// holding the worker through a 10 s handshake that cannot succeed. Once MQTT drops and
// its buffers come back, the attempt is allowed again.
constexpr uint32_t ALERT_MIN_FREE_HEAP = 70000;
constexpr size_t FB_MSG_MAX = 256;  // server reply kept for the dashboard, verbatim
constexpr size_t FB_BODY_MAX = 192;  // the last payload we sent, so it can be compared
constexpr size_t FB_KIND_MAX = 10;
constexpr size_t FB_VERDICT_MAX = 20;
constexpr size_t WIFI_KNOWN_MAX = 6;

// One log file per boot, in the card root: logDDMMYYYYNN.csv. NN counts the files the
// card already holds for the RTC's date, so a power cycle starts a new file and the
// earlier runs stay intact. Exactly one header line per file.
constexpr size_t LOG_NAME_MAX = 32;  // "logDDMMYYYYNN.csv" plus the terminator
constexpr size_t LOG_CHUNK = 1024;   // CSV bytes per echo/log message
constexpr size_t LOG_MAX_FILES = 40; // listing cap, so one JSON stays a sane size
constexpr const char* LOG_PREFIX = "log";
constexpr const char* LOG_SUFFIX = ".csv";
constexpr const char* LOG_HEADER = "timestamp,temperature,ambient,move,speed,arm,grip,alert";

constexpr const char* MQTT_HOST = "z16bf613.ala.asia-southeast1.emqxsl.com";
constexpr const char* TOPIC_CMD = "echo/cmd";
constexpr const char* TOPIC_STATE = "echo/state";
constexpr const char* TOPIC_PROBE = "echo/probe";
constexpr const char* TOPIC_TELEMETRY = "echo/telemetry";
constexpr const char* TOPIC_CONFIG = "echo/config";
constexpr const char* TOPIC_ALERT = "echo/alert";
constexpr const char* TOPIC_AVAILABILITY = "echo/availability";
constexpr const char* TOPIC_WIFI = "echo/wifi";
// Log listing and the CSV chunks of a requested file travel here, in both directions.
constexpr const char* TOPIC_LOG = "echo/log";
constexpr const char* AP_SSID = "echo-setup";

constexpr bool MQTT_ENABLED = sizeof(ECHO_MQTT_PASS) > 1;

constexpr size_t ALERT_URL_MAX = 160;
static_assert(sizeof(ECHO_ALERT_URL) <= ALERT_URL_MAX, "ECHO_ALERT_URL does not fit in Shared");

PsychicHttpServer server(80);
PsychicMqttClient mqtt;
Adafruit_MLX90614 mlx;
RTC_DS3231 rtc;
Preferences prefs;

// Everything tunable at runtime, in one block: the same fields are loaded from
// NVS, saved to NVS, parsed from echo/config and echoed in state/telemetry.
struct Tuning {
  float thresholdC = THRESHOLD_C_DEFAULT;
  uint32_t telemetryMs = TELEMETRY_MS_DEFAULT;
  uint32_t logMs = LOG_MS_DEFAULT;
  bool logEnabled = true;  // SD logging off = drive without touching the card
  int turnPct = TURN_PCT_DEFAULT;
  int rampStepPwm = RAMP_STEP_PWM_DEFAULT;
  uint32_t rampMs = RAMP_MS_DEFAULT;
  int brakePct = BRAKE_PCT_DEFAULT;
  uint32_t brakeMs = BRAKE_MS_DEFAULT;
  uint32_t coastMs = COAST_MS_DEFAULT;
  int armStepDeg = JOINT_STEP_DEFAULT;
  int gripStepDeg = JOINT_STEP_DEFAULT;
  uint32_t jointTickMs = JOINT_TICK_MS_DEFAULT;
  uint32_t armInterpMs = JOINT_INTERP_MS_DEFAULT;
  uint32_t gripInterpMs = JOINT_INTERP_MS_DEFAULT;
  uint32_t keepaliveMs = KEEPALIVE_MS_DEFAULT;
  uint32_t cmdTimeoutMs = CMD_TIMEOUT_MS_DEFAULT;
  int gripMaxDeg = GRIP_MAX_DEG_DEFAULT;
  int armMinUs = ARM_MIN_US_DEFAULT;
  int armMaxUs = ARM_MAX_US_DEFAULT;
  int gripMinUs = GRIP_MIN_US_DEFAULT;
  int gripMaxUs = GRIP_MAX_US_DEFAULT;
  uint32_t alertCooldownMs = ALERT_COOLDOWN_MS_DEFAULT;
  uint32_t staRebootSec = STA_REBOOT_SEC_DEFAULT;
  bool alertEnabled = true;
  uint32_t motorHz = PWM_HZ;
  uint8_t motorBits = PWM_BITS;
  int motorDutyPct = 100;  // ceiling on the duty sent to the H-bridge
  uint32_t servoHz = SERVO_HZ;
  bool autoReport = false;  // off: the panitia node takes the hotspot column alone
  char apSsid[AP_SSID_MAX] = {};
  char apPass[AP_PASS_MAX] = {};
  char alertUrl[ALERT_URL_MAX] = ECHO_ALERT_URL;

  // The AP name and password carry the constants above, which a member initializer
  // cannot copy into a char array.
  Tuning() {
    snprintf(apSsid, sizeof(apSsid), "%s", AP_SSID);
    snprintf(apPass, sizeof(apPass), "%s", ECHO_AP_PASS);
  }
};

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

  // Runtime motion timers, not persisted.
  uint32_t coastUntil = 0;  // millis deadline; 0 means no glide pending
  uint32_t brakeUntil = 0;  // millis deadline for the reverse pulse
  echo::Motors brakeTarget;
  int armPulse = 0;  // last pulse written, for calibration from the dashboard
  int gripPulse = 0;

  // Config, persisted to NVS.
  Tuning tuning;

  // Last sensor sample.
  float tObj = NAN;
  float tAmb = NAN;
  char rtcIso[24] = "";
  bool rtcOk = false;
  bool i2cOk = false;
  bool sdOk = false;
  uint32_t logLines = 0;
  char logFile[LOG_NAME_MAX] = "";  // the file this boot appends to
  bool alertActive = false;

  // Last Firebase upload, so the dashboard can show the real status code and the
  // body the server sent back instead of guessing whether it landed.
  uint32_t fbCode = 0;
  uint32_t fbAtMs = 0;
  uint32_t fbSent = 0;
  uint32_t fbOk = 0;
  char fbMsg[FB_MSG_MAX] = "";
  char fbBody[FB_BODY_MAX] = "";  // the JSON we PATCHed, so sent and returned compare
  char fbKind[FB_KIND_MAX] = "";
  char fbVerdict[FB_VERDICT_MAX] = "";  // "diterima" / "ditolak" / ... from the status code

  uint32_t pendingEpoch = 0;  // applied in loop() so I2C stays on one task
};

Shared shared;
portMUX_TYPE sharedMux = portMUX_INITIALIZER_UNLOCKED;

enum class JobType : uint8_t { LogLine, AlertPost, ApDown, LogList, LogRead, LogDelete };
struct Job {
  JobType type;
  uint32_t arg;           // byte offset for LogRead, unused otherwise
  char tag[FB_KIND_MAX];  // "alert" | "joint" | "test": reported back with the result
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
// The saved-network walk (netTries/netTryIdx) replaces the old single-attempt flag:
// each network in the list gets one try per outage, then the setup AP is the resting
// state. No background retries, no auto reboot.
uint32_t lastSampleMs = 0;
uint32_t lastLogMs = 0;
int servoArmApplied = -1;
int servoGripApplied = -1;
// The pulse span is tracked too: trimming it from the dashboard must re-drive the
// servo even when the angle itself did not change.
int servoArmMinUs = -1;
int servoArmMaxUs = -1;
int servoGripMinUs = -1;
int servoGripMaxUs = -1;
bool alertLatched = false;
uint32_t lastAlertMs = 0;
int lastReportBucket = -1;  // last 45 degree bucket pushed to Firebase
bool networkUp = false;
volatile bool apMode = false;
// Set while an AP teardown is queued for the worker, so loop() does not queue one per pass.
volatile bool apDropQueued = false;
bool serverStarted = false;
bool mdnsStarted = false;
bool mqttStarted = false;
// SNTP: armed on each MQTT session, applied once so the log timestamps and the RTC
// agree with the dashboard's clock.
bool ntpArmed = false;
uint32_t ntpDeadlineMs = 0;
// The card path of this boot's log file, set by logOpenBoot() before loop() runs.
char logPath[LOG_NAME_MAX] = "";

// Resolved as <MDNS_HOST>.local, i.e. http://echo.local/ on the same LAN.
constexpr char MDNS_HOST[] = "echo";

// ---- wifi manager ---------------------------------------------------------
// The WiFi mode is fixed at boot (see AGENTS.md): switching STA<->AP at runtime
// blocks the loop task and trips the watchdog. So a failed boot attempt raises the
// setup AP *alongside* STA, and loop() only ever calls WiFi.begin() to move networks.
char staSsid[WIFI_SSID_MAX] = "";
char staPass[WIFI_PASS_MAX] = "";
char pendingSsid[WIFI_SSID_MAX] = "";
char pendingPass[WIFI_PASS_MAX] = "";
bool staUp = false;
bool scanRunning = false;
bool scanReady = false;
bool scanFailed = false;
volatile bool wifiScanRequest = false;
uint32_t scanDeadlineMs = 0;
uint32_t staLostSince = 0;
volatile bool wifiJoinPending = false;
volatile bool rebootPending = false;
volatile bool resetPending = false;
bool resetInProgress = false;

bool staConfigured() { return staSsid[0] != '\0'; }

// Defined with the rest of the scan code, near serviceNetwork().
void requestWifiScan();
String wifiJson();
String stateJson();
// Defined with the worker task; commands only ever queue a job. `arg` carries the byte
// offset of a log read; the defaults live here so the definition has none.
void enqueue(JobType type, const char* text, const char* tag = "", uint32_t arg = 0);

bool credentialsSet() {
  return sizeof(ECHO_WIFI_SSID) > 1 && strcmp(ECHO_WIFI_SSID, "YOUR_WIFI_SSID") != 0;
}

void wifiLoad() {
  prefs.begin("echo", true);
  const String ssid = prefs.getString("ssid", "");
  const String pass = prefs.getString("pass", "");
  prefs.end();
  // NVS wins; secrets.h is the factory fallback, which is what a reset lands on.
  if (ssid.length()) {
    snprintf(staSsid, sizeof(staSsid), "%s", ssid.c_str());
    snprintf(staPass, sizeof(staPass), "%s", pass.c_str());
  } else if (credentialsSet()) {
    snprintf(staSsid, sizeof(staSsid), "%s", ECHO_WIFI_SSID);
    snprintf(staPass, sizeof(staPass), "%s", ECHO_WIFI_PASS);
  }
}

void wifiSave() {
  prefs.begin("echo", false);
  prefs.putString("ssid", staSsid);
  prefs.putString("pass", staPass);
  prefs.end();
}

// ---- saved networks -------------------------------------------------------
// Every network the rover has ever come up on is kept in NVS, most recent first, so
// moving it between locations does not mean retyping credentials. Passwords live here
// and in the active ssid/pass pair only; they are never published or logged.

struct SavedNet {
  char ssid[WIFI_SSID_MAX];
  char pass[WIFI_PASS_MAX];
};

void knownLoad(SavedNet* out, uint8_t& count) {
  prefs.begin("echo", true);
  count = prefs.getUChar("wifiN", 0);
  if (count > WIFI_KNOWN_MAX) count = WIFI_KNOWN_MAX;
  for (uint8_t i = 0; i < count; i++) {
    char ks[8];
    char kp[8];
    snprintf(ks, sizeof(ks), "w%us", i);
    snprintf(kp, sizeof(kp), "w%up", i);
    const String s = prefs.getString(ks, "");
    const String p = prefs.getString(kp, "");
    snprintf(out[i].ssid, sizeof(out[i].ssid), "%s", s.c_str());
    snprintf(out[i].pass, sizeof(out[i].pass), "%s", p.c_str());
  }
  prefs.end();
}

void knownSave(const SavedNet* list, uint8_t count) {
  prefs.begin("echo", false);
  prefs.putUChar("wifiN", count);
  for (uint8_t i = 0; i < WIFI_KNOWN_MAX; i++) {
    char ks[8];
    char kp[8];
    snprintf(ks, sizeof(ks), "w%us", i);
    snprintf(kp, sizeof(kp), "w%up", i);
    // Blank the tail: a forgotten network must not come back from a stale slot.
    prefs.putString(ks, i < count ? list[i].ssid : "");
    prefs.putString(kp, i < count ? list[i].pass : "");
  }
  prefs.end();
}

void knownRemember(const char* ssid, const char* pass) {
  if (!ssid || !ssid[0]) return;
  SavedNet list[WIFI_KNOWN_MAX];
  uint8_t count = 0;
  knownLoad(list, count);

  SavedNet next[WIFI_KNOWN_MAX];
  snprintf(next[0].ssid, sizeof(next[0].ssid), "%s", ssid);
  snprintf(next[0].pass, sizeof(next[0].pass), "%s", pass ? pass : "");
  uint8_t n = 1;
  for (uint8_t i = 0; i < count && n < WIFI_KNOWN_MAX; i++) {
    if (strcmp(list[i].ssid, ssid) == 0) continue;  // superseded by the entry just written
    next[n++] = list[i];
  }
  knownSave(next, n);
}

bool knownForget(const char* ssid) {
  SavedNet list[WIFI_KNOWN_MAX];
  uint8_t count = 0;
  knownLoad(list, count);
  SavedNet next[WIFI_KNOWN_MAX];
  uint8_t n = 0;
  bool removed = false;
  for (uint8_t i = 0; i < count; i++) {
    if (strcmp(list[i].ssid, ssid) == 0) {
      removed = true;
      continue;
    }
    next[n++] = list[i];
  }
  if (removed) knownSave(next, n);
  return removed;
}

// Join a network the device already knows by SSID alone: the passwords live in NVS, so
// the dashboard never has to retype one, and the active pair is checked first because a
// network can stay saved after it stops being the active one.
bool knownFindPass(const char* ssid, char* out, size_t size) {
  if (!ssid || !ssid[0]) return false;
  if (staConfigured() && strcmp(ssid, staSsid) == 0) {
    snprintf(out, size, "%s", staPass);
    return true;
  }
  SavedNet list[WIFI_KNOWN_MAX];
  uint8_t count = 0;
  knownLoad(list, count);
  for (uint8_t i = 0; i < count; i++) {
    if (strcmp(list[i].ssid, ssid) == 0) {
      snprintf(out, size, "%s", list[i].pass);
      return true;
    }
  }
  return false;
}

// Boot order for the STA walk: the active credentials first, then every saved network.
SavedNet netTries[WIFI_KNOWN_MAX + 1];
uint8_t netTryCount = 0;
uint8_t netTryIdx = 0;
uint32_t lastNetTryMs = 0;
volatile bool wifiReconnectPending = false;
volatile bool wifiForgetPending = false;
char pendingForget[WIFI_SSID_MAX] = "";

void buildNetTries() {
  netTryCount = 0;
  snprintf(netTries[netTryCount].ssid, sizeof(netTries[netTryCount].ssid), "%s", staSsid);
  snprintf(netTries[netTryCount].pass, sizeof(netTries[netTryCount].pass), "%s", staPass);
  if (netTries[netTryCount].ssid[0]) netTryCount++;

  SavedNet list[WIFI_KNOWN_MAX];
  uint8_t count = 0;
  knownLoad(list, count);
  for (uint8_t i = 0; i < count && netTryCount < WIFI_KNOWN_MAX + 1; i++) {
    bool dup = false;
    for (uint8_t j = 0; j < netTryCount; j++) {
      if (strcmp(netTries[j].ssid, list[i].ssid) == 0) dup = true;
    }
    if (dup) continue;
    netTries[netTryCount++] = list[i];
  }
}

uint8_t knownSsids(char out[WIFI_KNOWN_MAX][WIFI_SSID_MAX]) {
  SavedNet list[WIFI_KNOWN_MAX];
  uint8_t count = 0;
  knownLoad(list, count);
  for (uint8_t i = 0; i < count; i++) {
    snprintf(out[i], WIFI_SSID_MAX, "%s", list[i].ssid);
  }
  return count;
}

// Promote the most recently used saved network to the active pair. A factory reset
// clears that pair but keeps the list, so the rover can still reach a known network.
void knownPromoteFirst() {
  if (staConfigured()) return;
  SavedNet list[WIFI_KNOWN_MAX];
  uint8_t count = 0;
  knownLoad(list, count);
  if (!count) return;
  snprintf(staSsid, sizeof(staSsid), "%s", list[0].ssid);
  snprintf(staPass, sizeof(staPass), "%s", list[0].pass);
}

void requestWifiJoin(const char* ssid, const char* pass) {
  char s[WIFI_SSID_MAX];
  char p[WIFI_PASS_MAX];
  snprintf(s, sizeof(s), "%s", ssid ? ssid : "");
  snprintf(p, sizeof(p), "%s", pass ? pass : "");
  portENTER_CRITICAL(&sharedMux);
  memcpy(pendingSsid, s, sizeof(pendingSsid));
  memcpy(pendingPass, p, sizeof(pendingPass));
  wifiJoinPending = true;
  portEXIT_CRITICAL(&sharedMux);
}

// AP_STA, not AP: the setup AP is raised next to STA so a phone can reach the config
// page while the rover is still looking for its own network. Auto-reconnect is off so
// the only attempt is the one serviceNetwork() makes for the current outage.
void apStart() {
  // The one-argument call is what makes the AP open, so an empty password is passed as
  // "no password" instead of an empty string.
  if (shared.tuning.apPass[0]) {
    WiFi.softAP(shared.tuning.apSsid, shared.tuning.apPass);
  } else {
    WiFi.softAP(shared.tuning.apSsid);
  }
  Serial.printf("[wifi] setup AP ssid=\"%s\" %s at %s\n", shared.tuning.apSsid,
                shared.tuning.apPass[0] ? "wpa2" : "open (no password)",
                WiFi.softAPIP().toString().c_str());
}

void raiseSetupAp() {
  apMode = true;
  WiFi.setAutoReconnect(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  apStart();
  Serial.println("[wifi] no STA link, waiting in the setup AP");
}

// Runs on the echo-worker task, never on loop(): switching STA<->AP from the loop task
// blocks it and trips TG1WDT_SYS_RESET. The STA link is already up when this is queued,
// so the AP is only taken down, which is what makes the join visibly "work".
void dropSetupAp() {
  apDropQueued = false;
  if (!apMode) return;
  Serial.println("[wifi] STA is up, turning the setup AP off");
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  apMode = false;
  portENTER_CRITICAL(&sharedMux);
  shared.dirty = true;
  portEXIT_CRITICAL(&sharedMux);
  Serial.printf("[wifi] AP off, STA ip=%s\n", WiFi.localIP().toString().c_str());
}

Shared snapshot() {
  Shared copy;
  portENTER_CRITICAL(&sharedMux);
  copy = shared;
  portEXIT_CRITICAL(&sharedMux);
  return copy;
}

// Duty scale in force right now. Written only by servicePwm() on the loop task and
// read by writeMotor(), which is also only reached from the loop task.
struct PwmState {
  uint8_t bits = PWM_BITS;  // LEDC resolution, so the duty span is (1 << bits) - 1
  int dutyPct = 100;        // ceiling on the duty sent to the H-bridge
};
PwmState pwm;

// What the LEDC channels are currently programmed with, so servicePwm() can tell a
// real change from a per-loop read.
struct PwmApplied {
  uint32_t motorHz = 0;
  uint8_t motorBits = 0;
  uint32_t servoHz = 0;
  int dutyPct = 0;
};
PwmApplied pwmApplied;

void writeMotor(uint8_t in1, uint8_t in2, uint8_t en, int percent) {
  const bool forward = percent >= 0;
  digitalWrite(in1, forward ? HIGH : LOW);
  digitalWrite(in2, forward ? LOW : HIGH);
  const uint32_t span = (1u << pwm.bits) - 1u;
  const uint32_t scaled = (static_cast<uint32_t>(abs(percent)) * pwm.dutyPct) / 100u;
  ledcWrite(en, (scaled * span) / 100u);
}

void driveMotors(const echo::Motors& motors) {
  writeMotor(PIN_IN1, PIN_IN2, PIN_ENA, motors.left);
  // The right gearbox is mounted mirrored, so IN3/IN4 are driven in reverse
  // order. Without this swap fwd makes the rover spin right and right makes it
  // drive forward.
  writeMotor(PIN_IN4, PIN_IN3, PIN_ENB, motors.right);
}

int writeServo(uint8_t pin, int deg, int maxDeg, int minUs, int maxUs) {
  const int pulse = echo::servoPulseUsSpan(deg, maxDeg, minUs, maxUs);
  ledcWrite(pin, echo::servoDuty(pulse, SERVO_MAX_DUTY));
  return pulse;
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
  const Tuning& cfg = shared.tuning;
  if (stopping && wasMoving && !hardStop && shared.coastUntil == 0 && cfg.coastMs > 0) {
    // First stop after driving: hold the previous target for the glide window.
    // ramp() starts the reverse pulse when that window closes.
    shared.coastUntil = now + cfg.coastMs;
  } else if (stopping && cfg.brakeMs > 0) {
    // An explicit brake (release from another tab or a lost focus) skips the glide
    // and drives the wheels the other way from the speed they carry right now.
    const echo::Motors counter = echo::brakeTargetFor(shared.actual, cfg.brakePct);
    shared.coastUntil = 0;
    shared.brakeTarget = counter;
    shared.brakeUntil = (counter.left || counter.right) ? now + cfg.brakeMs : 0;
    shared.target = counter;
  } else {
    // A repeated stop with no brake configured just cuts the target.
    shared.coastUntil = 0;
    shared.brakeUntil = 0;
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
  turnPct = shared.tuning.turnPct;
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
  // The grip ceiling is locked at 70; the operating limit below it is a setting, so
  // the claw can be brought up gently while it is being calibrated.
  shared.arm = echo::clampArm(arm);
  shared.grip = echo::clampJoint(grip, shared.tuning.gripMaxDeg);
  shared.dirty = true;
  portEXIT_CRITICAL(&sharedMux);
}

// ---- tuning ---------------------------------------------------------------
// One block for everything adjustable at runtime. The dashboard writes it on
// echo/config, the device clamps it, stores it in NVS and echoes it back.

void clampTuning(Tuning& t) {
  t.telemetryMs = t.telemetryMs < 250 ? 250 : t.telemetryMs;
  t.logMs = t.logMs < 250 ? 250 : t.logMs;
  // The turn knob is signed: 0 stops the inner wheel (pivot), 100 matches it to the
  // outer one (straight), and a negative value counter-rotates for a tight spin.
  t.turnPct = t.turnPct < -echo::TURN_GAIN_LIMIT ? -echo::TURN_GAIN_LIMIT
              : (t.turnPct > echo::TURN_GAIN_LIMIT ? echo::TURN_GAIN_LIMIT : t.turnPct);
  t.rampStepPwm = t.rampStepPwm < 1 ? 1 : (t.rampStepPwm > RAMP_STEP_PWM_MAX ? RAMP_STEP_PWM_MAX : t.rampStepPwm);
  t.rampMs =
      t.rampMs < RAMP_MS_MIN ? RAMP_MS_MIN : (t.rampMs > RAMP_MS_MAX ? RAMP_MS_MAX : t.rampMs);
  t.brakePct = t.brakePct < 0 ? 0 : (t.brakePct > 100 ? 100 : t.brakePct);
  t.brakeMs = t.brakeMs > BRAKE_MS_MAX ? BRAKE_MS_MAX : t.brakeMs;
  t.coastMs = t.coastMs > COAST_MS_MAX ? COAST_MS_MAX : t.coastMs;
  t.armStepDeg = t.armStepDeg < 1 ? 1 : (t.armStepDeg > JOINT_STEP_MAX ? JOINT_STEP_MAX : t.armStepDeg);
  t.gripStepDeg =
      t.gripStepDeg < 1 ? 1 : (t.gripStepDeg > JOINT_STEP_MAX ? JOINT_STEP_MAX : t.gripStepDeg);
  t.jointTickMs =
      t.jointTickMs < 10 ? 10 : (t.jointTickMs > JOINT_TICK_MS_MAX ? JOINT_TICK_MS_MAX : t.jointTickMs);
  t.armInterpMs = t.armInterpMs > JOINT_INTERP_MS_MAX ? JOINT_INTERP_MS_MAX : t.armInterpMs;
  t.gripInterpMs = t.gripInterpMs > JOINT_INTERP_MS_MAX ? JOINT_INTERP_MS_MAX : t.gripInterpMs;
  t.keepaliveMs = t.keepaliveMs < 50 ? 50 : (t.keepaliveMs > KEEPALIVE_MS_MAX ? KEEPALIVE_MS_MAX : t.keepaliveMs);
  t.cmdTimeoutMs = t.cmdTimeoutMs < CMD_TIMEOUT_MS_MIN
                       ? CMD_TIMEOUT_MS_MIN
                       : (t.cmdTimeoutMs > CMD_TIMEOUT_MS_MAX ? CMD_TIMEOUT_MS_MAX : t.cmdTimeoutMs);
  // 70 is the mechanical stop of the claw, so the ceiling stays locked there.
  t.gripMaxDeg = t.gripMaxDeg < 1
                     ? 1
                     : (t.gripMaxDeg > echo::GRIP_HARD_MAX_DEG ? echo::GRIP_HARD_MAX_DEG
                                                               : t.gripMaxDeg);
  t.armMinUs = t.armMinUs < SERVO_TRIM_MIN ? SERVO_TRIM_MIN : (t.armMinUs > 1500 ? 1500 : t.armMinUs);
  t.armMaxUs = t.armMaxUs < 1500 ? 1500 : (t.armMaxUs > SERVO_TRIM_MAX ? SERVO_TRIM_MAX : t.armMaxUs);
  t.gripMinUs = t.gripMinUs < SERVO_TRIM_MIN ? SERVO_TRIM_MIN : (t.gripMinUs > 1500 ? 1500 : t.gripMinUs);
  t.gripMaxUs = t.gripMaxUs < 800 ? 800 : (t.gripMaxUs > SERVO_TRIM_MAX ? SERVO_TRIM_MAX : t.gripMaxUs);
  // A span that runs backwards would invert the joint.
  if (t.armMaxUs - t.armMinUs < 200) t.armMaxUs = t.armMinUs + 200;
  if (t.gripMaxUs - t.gripMinUs < 200) t.gripMaxUs = t.gripMinUs + 200;
  t.alertCooldownMs =
      t.alertCooldownMs > ALERT_COOLDOWN_MS_MAX ? ALERT_COOLDOWN_MS_MAX : t.alertCooldownMs;
  t.staRebootSec = t.staRebootSec > STA_REBOOT_SEC_MAX ? STA_REBOOT_SEC_MAX : t.staRebootSec;
  t.motorHz =
      t.motorHz < MOTOR_HZ_MIN ? MOTOR_HZ_MIN : (t.motorHz > MOTOR_HZ_MAX ? MOTOR_HZ_MAX : t.motorHz);
  t.motorBits = t.motorBits < MOTOR_BITS_MIN
                    ? MOTOR_BITS_MIN
                    : (t.motorBits > MOTOR_BITS_MAX ? MOTOR_BITS_MAX : t.motorBits);
  t.motorDutyPct = t.motorDutyPct < MOTOR_DUTY_MIN
                       ? MOTOR_DUTY_MIN
                       : (t.motorDutyPct > 100 ? 100 : t.motorDutyPct);
  t.servoHz =
      t.servoHz < SERVO_HZ_MIN ? SERVO_HZ_MIN : (t.servoHz > SERVO_HZ_MAX ? SERVO_HZ_MAX : t.servoHz);
  t.apSsid[AP_SSID_MAX - 1] = '\0';
  t.apPass[AP_PASS_MAX - 1] = '\0';
  t.alertUrl[ALERT_URL_MAX - 1] = '\0';
  if (t.apSsid[0] == '\0') snprintf(t.apSsid, sizeof(t.apSsid), "%s", AP_SSID);
  // An empty AP password is the open-AP setting and is kept: the setup AP exists only
  // to move the rover to another network, so there is no secret to protect.
}

void tuningSave(const Tuning& t) {
  prefs.begin("echo", false);
  prefs.putFloat("thr", t.thresholdC);
  prefs.putUInt("telMs", t.telemetryMs);
  prefs.putUInt("logMs", t.logMs);
  prefs.putBool("logEn", t.logEnabled);
  prefs.putInt("turn", t.turnPct);
  prefs.putInt("rStep", t.rampStepPwm);
  prefs.putUInt("rMs", t.rampMs);
  prefs.putInt("brk", t.brakePct);
  prefs.putUInt("brkMs", t.brakeMs);
  prefs.putUInt("coast", t.coastMs);
  prefs.putInt("aStep", t.armStepDeg);
  prefs.putInt("gStep", t.gripStepDeg);
  prefs.putUInt("jTick", t.jointTickMs);
  prefs.putUInt("aInt", t.armInterpMs);
  prefs.putUInt("gInt", t.gripInterpMs);
  prefs.putUInt("kaMs", t.keepaliveMs);
  prefs.putUInt("cmdTo", t.cmdTimeoutMs);
  prefs.putInt("gMax", t.gripMaxDeg);
  prefs.putInt("aMin", t.armMinUs);
  prefs.putInt("aMax", t.armMaxUs);
  prefs.putInt("gMin", t.gripMinUs);
  prefs.putInt("gMaxU", t.gripMaxUs);
  prefs.putUInt("aCool", t.alertCooldownMs);
  prefs.putUInt("staLost", t.staRebootSec);
  prefs.putBool("alert", t.alertEnabled);
  prefs.putUInt("mHz", t.motorHz);
  prefs.putUChar("mBits", t.motorBits);
  prefs.putInt("mDuty", t.motorDutyPct);
  prefs.putUInt("sHz", t.servoHz);
  prefs.putBool("autoFb", t.autoReport);
  prefs.putString("apSsid", t.apSsid);
  prefs.putString("apPass", t.apPass);
  prefs.putString("url", t.alertUrl);
  prefs.end();
}

void tuningLoad(Tuning& t) {
  prefs.begin("echo", true);
  t.thresholdC = prefs.getFloat("thr", THRESHOLD_C_DEFAULT);
  t.telemetryMs = prefs.getUInt("telMs", TELEMETRY_MS_DEFAULT);
  t.logMs = prefs.getUInt("logMs", LOG_MS_DEFAULT);
  t.logEnabled = prefs.getBool("logEn", true);
  t.turnPct = prefs.getInt("turn", TURN_PCT_DEFAULT);
  t.rampStepPwm = prefs.getInt("rStep", RAMP_STEP_PWM_DEFAULT);
  t.rampMs = prefs.getUInt("rMs", RAMP_MS_DEFAULT);
  t.brakePct = prefs.getInt("brk", BRAKE_PCT_DEFAULT);
  t.brakeMs = prefs.getUInt("brkMs", BRAKE_MS_DEFAULT);
  t.coastMs = prefs.getUInt("coast", COAST_MS_DEFAULT);
  t.armStepDeg = prefs.getInt("aStep", JOINT_STEP_DEFAULT);
  t.gripStepDeg = prefs.getInt("gStep", JOINT_STEP_DEFAULT);
  t.jointTickMs = prefs.getUInt("jTick", JOINT_TICK_MS_DEFAULT);
  t.armInterpMs = prefs.getUInt("aInt", JOINT_INTERP_MS_DEFAULT);
  t.gripInterpMs = prefs.getUInt("gInt", JOINT_INTERP_MS_DEFAULT);
  t.keepaliveMs = prefs.getUInt("kaMs", KEEPALIVE_MS_DEFAULT);
  t.cmdTimeoutMs = prefs.getUInt("cmdTo", CMD_TIMEOUT_MS_DEFAULT);
  t.gripMaxDeg = prefs.getInt("gMax", GRIP_MAX_DEG_DEFAULT);
  t.armMinUs = prefs.getInt("aMin", ARM_MIN_US_DEFAULT);
  t.armMaxUs = prefs.getInt("aMax", ARM_MAX_US_DEFAULT);
  t.gripMinUs = prefs.getInt("gMin", GRIP_MIN_US_DEFAULT);
  t.gripMaxUs = prefs.getInt("gMaxU", GRIP_MAX_US_DEFAULT);
  t.alertCooldownMs = prefs.getUInt("aCool", ALERT_COOLDOWN_MS_DEFAULT);
  t.staRebootSec = prefs.getUInt("staLost", STA_REBOOT_SEC_DEFAULT);
  t.alertEnabled = prefs.getBool("alert", true);
  t.motorHz = prefs.getUInt("mHz", PWM_HZ);
  t.motorBits = prefs.getUChar("mBits", PWM_BITS);
  t.motorDutyPct = prefs.getInt("mDuty", 100);
  t.servoHz = prefs.getUInt("sHz", SERVO_HZ);
  t.autoReport = prefs.getBool("autoFb", false);
  const String apSsid = prefs.getString("apSsid", AP_SSID);
  String apPass = prefs.getString("apPass", ECHO_AP_PASS);
  // The first firmware password-protected the setup AP; it is open now, so a stored
  // legacy value is dropped rather than locking the AP the user cannot guess into.
  if (apPass == "echo-setup") apPass = "";
  const String url = prefs.getString("url", ECHO_ALERT_URL);
  prefs.end();
  snprintf(t.apSsid, sizeof(t.apSsid), "%s", apSsid.c_str());
  snprintf(t.apPass, sizeof(t.apPass), "%s", apPass.c_str());
  snprintf(t.alertUrl, sizeof(t.alertUrl), "%s", url.c_str());
  clampTuning(t);
}

bool sameTuning(const Tuning& a, const Tuning& b) {
  return a.thresholdC == b.thresholdC && a.telemetryMs == b.telemetryMs && a.logMs == b.logMs &&
         a.logEnabled == b.logEnabled &&
         a.turnPct == b.turnPct && a.rampStepPwm == b.rampStepPwm && a.rampMs == b.rampMs &&
         a.brakePct == b.brakePct && a.brakeMs == b.brakeMs && a.coastMs == b.coastMs &&
         a.armStepDeg == b.armStepDeg && a.gripStepDeg == b.gripStepDeg &&
         a.jointTickMs == b.jointTickMs && a.armInterpMs == b.armInterpMs &&
         a.gripInterpMs == b.gripInterpMs && a.keepaliveMs == b.keepaliveMs &&
         a.cmdTimeoutMs == b.cmdTimeoutMs && a.gripMaxDeg == b.gripMaxDeg &&
         a.armMinUs == b.armMinUs && a.armMaxUs == b.armMaxUs && a.gripMinUs == b.gripMinUs &&
         a.gripMaxUs == b.gripMaxUs && a.alertCooldownMs == b.alertCooldownMs &&
         a.staRebootSec == b.staRebootSec && a.alertEnabled == b.alertEnabled &&
         a.motorHz == b.motorHz && a.motorBits == b.motorBits &&
         a.motorDutyPct == b.motorDutyPct && a.servoHz == b.servoHz &&
         a.autoReport == b.autoReport &&
         strcmp(a.apSsid, b.apSsid) == 0 && strcmp(a.apPass, b.apPass) == 0 &&
         strcmp(a.alertUrl, b.alertUrl) == 0;
}

// Overloads on the target type keep tuningFromJson to one readable line per field.
void readNum(JsonVariantConst body, const char* key, float& out) {
  const JsonVariantConst value = body[key];
  if (value.is<float>()) out = value.as<float>();
}

void readNum(JsonVariantConst body, const char* key, int& out) {
  const JsonVariantConst value = body[key];
  if (value.is<long long>()) out = static_cast<int>(value.as<long long>());
}

void readNum(JsonVariantConst body, const char* key, uint32_t& out) {
  const JsonVariantConst value = body[key];
  if (value.is<long long>()) out = static_cast<uint32_t>(value.as<long long>());
}

void readNum(JsonVariantConst body, const char* key, uint8_t& out) {
  const JsonVariantConst value = body[key];
  if (value.is<long long>()) out = static_cast<uint8_t>(value.as<long long>());
}

void readBool(JsonVariantConst body, const char* key, bool& out) {
  const JsonVariantConst value = body[key];
  if (value.is<bool>()) out = value.as<bool>();
}

void readStr(JsonVariantConst body, const char* key, char* out, size_t size) {
  const JsonVariantConst value = body[key];
  if (value.is<const char*>()) snprintf(out, size, "%s", value.as<const char*>());
}

void tuningFromJson(JsonVariantConst body, Tuning& t) {
  readNum(body, "thresholdC", t.thresholdC);
  readNum(body, "telemetryMs", t.telemetryMs);
  readNum(body, "logMs", t.logMs);
  readBool(body, "logEnabled", t.logEnabled);
  readNum(body, "turnPct", t.turnPct);
  readNum(body, "rampStepPwm", t.rampStepPwm);
  readNum(body, "rampMs", t.rampMs);
  readNum(body, "brakePct", t.brakePct);
  readNum(body, "brakeMs", t.brakeMs);
  readNum(body, "coastMs", t.coastMs);
  readNum(body, "armStepDeg", t.armStepDeg);
  readNum(body, "gripStepDeg", t.gripStepDeg);
  readNum(body, "jointTickMs", t.jointTickMs);
  readNum(body, "armInterpMs", t.armInterpMs);
  readNum(body, "gripInterpMs", t.gripInterpMs);
  readNum(body, "keepaliveMs", t.keepaliveMs);
  readNum(body, "cmdTimeoutMs", t.cmdTimeoutMs);
  readNum(body, "gripMaxDeg", t.gripMaxDeg);
  readNum(body, "armMinUs", t.armMinUs);
  readNum(body, "armMaxUs", t.armMaxUs);
  readNum(body, "gripMinUs", t.gripMinUs);
  readNum(body, "gripMaxUs", t.gripMaxUs);
  readNum(body, "alertCooldownMs", t.alertCooldownMs);
  readNum(body, "staRebootSec", t.staRebootSec);
  readNum(body, "motorHz", t.motorHz);
  readNum(body, "motorBits", t.motorBits);
  readNum(body, "motorDutyPct", t.motorDutyPct);
  readNum(body, "servoHz", t.servoHz);
  readBool(body, "alertEnabled", t.alertEnabled);
  readBool(body, "autoReport", t.autoReport);
  readStr(body, "apSsid", t.apSsid, sizeof(t.apSsid));
  readStr(body, "apPass", t.apPass, sizeof(t.apPass));
  readStr(body, "alertUrl", t.alertUrl, sizeof(t.alertUrl));
  clampTuning(t);
}

void tuningToJson(JsonDocument& doc, const Tuning& t) {
  doc["thresholdC"] = t.thresholdC;
  doc["telemetryMs"] = t.telemetryMs;
  doc["logMs"] = t.logMs;
  doc["logEnabled"] = t.logEnabled;
  doc["turnPct"] = t.turnPct;
  doc["rampStepPwm"] = t.rampStepPwm;
  doc["rampMs"] = t.rampMs;
  doc["brakePct"] = t.brakePct;
  doc["brakeMs"] = t.brakeMs;
  doc["coastMs"] = t.coastMs;
  doc["armStepDeg"] = t.armStepDeg;
  doc["gripStepDeg"] = t.gripStepDeg;
  doc["jointTickMs"] = t.jointTickMs;
  doc["armInterpMs"] = t.armInterpMs;
  doc["gripInterpMs"] = t.gripInterpMs;
  doc["keepaliveMs"] = t.keepaliveMs;
  doc["cmdTimeoutMs"] = t.cmdTimeoutMs;
  doc["gripMaxDeg"] = t.gripMaxDeg;
  doc["armMinUs"] = t.armMinUs;
  doc["armMaxUs"] = t.armMaxUs;
  doc["gripMinUs"] = t.gripMinUs;
  doc["gripMaxUs"] = t.gripMaxUs;
  doc["alertCooldownMs"] = t.alertCooldownMs;
  doc["staRebootSec"] = t.staRebootSec;
  doc["alertEnabled"] = t.alertEnabled;
  doc["motorHz"] = t.motorHz;
  doc["motorBits"] = t.motorBits;
  doc["motorDutyPct"] = t.motorDutyPct;
  doc["servoHz"] = t.servoHz;
  doc["autoReport"] = t.autoReport;
  doc["apSsid"] = t.apSsid;
  doc["apPass"] = t.apPass;
  doc["alertUrl"] = t.alertUrl;
}

void loadConfig() {
  Tuning t = shared.tuning;  // starts from the defaults the struct carries
  tuningLoad(t);
  portENTER_CRITICAL(&sharedMux);
  shared.tuning = t;
  shared.coastUntil = 0;
  shared.brakeUntil = 0;
  portEXIT_CRITICAL(&sharedMux);
}

// Config arrives on echo/config (retained), so the device picks up the last values
// as soon as it subscribes. NVS is written only when something actually changed.
void applyConfig(JsonVariantConst body) {
  // A factory reset clears NVS and restarts; the retained config that arrives on the
  // way out must not write those keys back.
  if (resetInProgress) return;

  // WiFi and system keys travel on the same topic but live outside Tuning: the WiFi
  // password must never be echoed in state, telemetry or the retained config copy.
  if (body["reboot"] | false) rebootPending = true;
  if (body["reset"] | false) resetPending = true;
  const char* wifiSsid = body["wifiSsid"] | "";
  if (wifiSsid[0]) requestWifiJoin(wifiSsid, body["wifiPass"] | "");

  // Forgetting writes NVS and re-reads the list, so it runs from loop() like the join.
  const char* wifiForget = body["wifiForget"] | "";
  if (wifiForget[0]) {
    portENTER_CRITICAL(&sharedMux);
    snprintf(pendingForget, sizeof(pendingForget), "%s", wifiForget);
    wifiForgetPending = true;
    portEXIT_CRITICAL(&sharedMux);
  }

  const Shared cur = snapshot();
  Tuning next = cur.tuning;
  uint32_t epoch = 0;

  const JsonVariantConst epochJson = body["epoch"];
  // Refuse implausible epochs: 1.6e9 is 2020-09, anything less means a bad client.
  if (epochJson.is<long long>() && epochJson.as<uint32_t>() > 1600000000u) {
    epoch = epochJson.as<uint32_t>();
  }

  tuningFromJson(body, next);

  portENTER_CRITICAL(&sharedMux);
  shared.tuning = next;
  if (epoch) shared.pendingEpoch = epoch;
  portEXIT_CRITICAL(&sharedMux);

  if (sameTuning(next, cur.tuning)) return;
  tuningSave(next);
  // Push the new values out in echo/state on the next pass instead of waiting for the
  // 5 s heartbeat, so the dashboard sees its own save land.
  portENTER_CRITICAL(&sharedMux);
  shared.dirty = true;
  portEXIT_CRITICAL(&sharedMux);
  Serial.printf("[cfg] thr=%.1f tel=%lu log=%lu turn=%d rStepPwm=%d rMs=%lu brk=%d/%lums coast=%lu "
                "armStep=%d gripStep=%d tick=%lu interp=%lu/%lu ka=%lu cmdTo=%lu gMax=%d "
                "us=%d/%d/%d/%d aCool=%lu staLost=%lu alert=%d\n",
                next.thresholdC, static_cast<unsigned long>(next.telemetryMs),
                static_cast<unsigned long>(next.logMs), next.turnPct, next.rampStepPwm,
                static_cast<unsigned long>(next.rampMs), next.brakePct,
                static_cast<unsigned long>(next.brakeMs), static_cast<unsigned long>(next.coastMs),
                next.armStepDeg, next.gripStepDeg, static_cast<unsigned long>(next.jointTickMs),
                static_cast<unsigned long>(next.armInterpMs),
                static_cast<unsigned long>(next.gripInterpMs),
                static_cast<unsigned long>(next.keepaliveMs),
                static_cast<unsigned long>(next.cmdTimeoutMs), next.gripMaxDeg, next.armMinUs,
                next.armMaxUs, next.gripMinUs, next.gripMaxUs,
                static_cast<unsigned long>(next.alertCooldownMs),
                static_cast<unsigned long>(next.staRebootSec), next.alertEnabled ? 1 : 0);
}

String statusJson() {
  const Shared state = snapshot();
  const uint32_t now = millis();

  JsonDocument doc;
  doc["uptimeMs"] = now;
  doc["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  const bool sta = WiFi.status() == WL_CONNECTED;
  doc["apMode"] = apMode;
  doc["staUp"] = sta;
  doc["staSsid"] = staSsid;
  doc["apSsid"] = state.tuning.apSsid;
  doc["apIp"] = apMode ? WiFi.softAPIP().toString() : String("");
  doc["ip"] = sta ? WiFi.localIP().toString()
                  : (apMode ? WiFi.softAPIP().toString() : String(""));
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
  doc["coasting"] = state.coastUntil != 0;
  doc["braking"] = state.brakeUntil != 0;
  doc["move"] = state.move;
  doc["arm"] = state.arm;
  doc["grip"] = state.grip;
  doc["armPulse"] = state.armPulse;
  doc["gripPulse"] = state.gripPulse;
  tuningToJson(doc, state.tuning);
  doc["sdOk"] = state.sdOk;
  doc["i2cOk"] = state.i2cOk;
  doc["logLines"] = state.logLines;
  doc["logFile"] = state.logFile;
  doc["team"] = ECHO_TEAM;
  doc["fbCode"] = state.fbCode;
  doc["fbMsg"] = state.fbMsg;
  doc["fbBody"] = state.fbBody;
  doc["fbKind"] = state.fbKind;
  doc["fbVerdict"] = state.fbVerdict;
  doc["fbSent"] = state.fbSent;
  doc["fbOk"] = state.fbOk;
  doc["fbAgeMs"] = state.fbAtMs ? now - state.fbAtMs : 0;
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
  // Scan results go out on the retained echo/wifi topic, so the dashboard can move the
  // device to another network without being on the same LAN.
  if (body["wifiScan"] | false) requestWifiScan();

  // SD log files. All three read or write the card, so the worker task runs them and
  // answers on echo/log; loop() only queues the request.
  if (body["logList"] | false) enqueue(JobType::LogList, "");
  const char* logRead = body["logRead"] | "";
  if (logRead[0]) {
    uint32_t offset = 0;
    const JsonVariantConst offsetJson = body["logOffset"];
    if (offsetJson.is<long long>()) offset = static_cast<uint32_t>(offsetJson.as<long long>());
    enqueue(JobType::LogRead, logRead, "", offset);
  }
  const char* logDelete = body["logDelete"] | "";
  if (logDelete[0]) enqueue(JobType::LogDelete, logDelete);

  // The dashboard's Firebase test button: the same single-key payload a threshold alert
  // sends, so a green test means the real hotspot write works and nothing else.
  if (body["fbTest"] | false) {
    enqueue(JobType::AlertPost, "{\"hotspot\":true}", "test");
  }
}

esp_err_t sendJson(PsychicResponse* response, const String& json, int code = 200) {
  response->setCode(code);
  response->setContentType("application/json");
  response->addHeader("Cache-Control", "no-store");
  response->setContent(reinterpret_cast<const uint8_t*>(json.c_str()), json.length());
  return response->send();
}

esp_err_t onStatus(PsychicRequest*, PsychicResponse* response) { return sendJson(response, stateJson()); }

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

// ---- wifi / system routes -------------------------------------------------

esp_err_t onWifiScan(PsychicRequest*, PsychicResponse* response) {
  // GET reuses a result that is already cached; POST forces a fresh sweep.
  if (!scanRunning && !scanReady) requestWifiScan();
  return sendJson(response, wifiJson());
}

esp_err_t onWifiScanStart(PsychicRequest*, PsychicResponse* response) {
  requestWifiScan();
  return sendJson(response, wifiJson());
}

esp_err_t onWifiStatus(PsychicRequest*, PsychicResponse* response) {
  return sendJson(response, wifiJson());
}

esp_err_t onWifiJoin(PsychicRequest* request, PsychicResponse* response) {
  JsonDocument doc;
  if (deserializeJson(doc, request->body()) != DeserializationError::Ok) {
    return sendJson(response, "{\"error\":\"invalid json\"}", 400);
  }
  const char* ssid = doc["ssid"] | "";
  if (!ssid[0]) return sendJson(response, "{\"error\":\"ssid required\"}", 400);
  requestWifiJoin(ssid, doc["pass"] | "");
  return sendJson(response, "{\"ok\":true,\"connecting\":true}");
}

bool confirmed(PsychicRequest* request) {
  JsonDocument doc;
  if (deserializeJson(doc, request->body()) != DeserializationError::Ok) return false;
  return doc["confirm"] | false;
}

esp_err_t onReboot(PsychicRequest* request, PsychicResponse* response) {
  if (!confirmed(request)) return sendJson(response, "{\"error\":\"confirm required\"}", 400);
  rebootPending = true;
  return sendJson(response, "{\"ok\":true,\"rebooting\":true}");
}

esp_err_t onReset(PsychicRequest* request, PsychicResponse* response) {
  if (!confirmed(request)) return sendJson(response, "{\"error\":\"confirm required\"}", 400);
  resetPending = true;
  return sendJson(response, "{\"ok\":true,\"resetting\":true}");
}

// ---- background worker ----------------------------------------------------
// SD appends and the TLS alert POST block for tens to hundreds of milliseconds, so
// they run here. loop() only pushes onto the queue, which never blocks.

void enqueue(JobType type, const char* text, const char* tag, uint32_t arg) {
  if (!jobQueue) return;
  Job job;
  job.type = type;
  job.arg = arg;
  snprintf(job.tag, sizeof(job.tag), "%s", tag ? tag : "");
  snprintf(job.text, sizeof(job.text), "%s", text);
  if (xQueueSend(jobQueue, &job, 0) != pdTRUE) {
    jobsDropped++;
    Serial.printf("[worker] queue full, dropped %lu\n", static_cast<unsigned long>(jobsDropped));
  }
}

// ---- SD log files ---------------------------------------------------------
// Files are named logDDMMYYYYNN.csv. NN is the boot counter for that date: the card is
// scanned at startup and the next free number is taken, so switching the rover off and
// on again continues the series instead of overwriting the previous run.

// Only names this firmware writes are accepted, so a stray command cannot open or
// remove something else on the card.
bool logSafeName(const char* name) {
  if (!name || !name[0]) return false;
  const size_t len = strlen(name);
  if (len >= LOG_NAME_MAX || len <= strlen(LOG_SUFFIX)) return false;
  if (strncmp(name, LOG_PREFIX, strlen(LOG_PREFIX)) != 0) return false;
  if (strcmp(name + len - strlen(LOG_SUFFIX), LOG_SUFFIX) != 0) return false;
  for (size_t i = 0; i < len; i++) {
    const char c = name[i];
    if (!isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_') return false;
  }
  return true;
}

// Rows in an existing file, header excluded: what the dashboard shows as "rows".
uint32_t logCountLines(const char* path) {
  File file = SD.open(path, FILE_READ);
  if (!file) return 0;
  char buf[256];
  bool header = true;
  uint32_t rows = 0;
  while (true) {
    const int n = file.read(reinterpret_cast<uint8_t*>(buf), sizeof(buf));
    if (n <= 0) break;
    for (int i = 0; i < n; i++) {
      if (buf[i] != '\n') continue;
      if (header) header = false;
      else rows++;
    }
  }
  file.close();
  return rows;
}

// Picks this boot's file from the RTC date and the files already on the card.
void logOpenBoot() {
  if (!sdReady) return;

  uint16_t year = 0;
  uint8_t month = 0;
  uint8_t day = 0;
  if (rtcReady) {
    const DateTime dt = rtc.now();
    if (dt.year() >= 2020) {
      year = dt.year();
      month = dt.month();
      day = dt.day();
    }
  }

  char prefix[24];
  snprintf(prefix, sizeof(prefix), "%s%02u%02u%04u", LOG_PREFIX, day, month, year);

  int last = 0;
  File root = SD.open("/");
  if (root) {
    for (File entry = root.openNextFile(); entry; entry = root.openNextFile()) {
      if (!entry.isDirectory()) {
        const char* raw = entry.name();
        const char* base = raw[0] == '/' ? raw + 1 : raw;
        if (strncmp(base, prefix, strlen(prefix)) == 0) {
          const long n = strtol(base + strlen(prefix), nullptr, 10);
          if (n > last && n < 100) last = static_cast<int>(n);
        }
      }
      entry.close();
    }
    root.close();
  }
  // 99 boots in one day is far past any real run; wrap rather than grow the name.
  const int next = last >= 99 ? 1 : last + 1;

  char name[LOG_NAME_MAX];
  snprintf(name, sizeof(name), "%s%02d%s", prefix, next, LOG_SUFFIX);
  snprintf(logPath, sizeof(logPath), "/%s", name);

  const uint32_t rows = logCountLines(logPath);  // 0 when the file is new
  portENTER_CRITICAL(&sharedMux);
  snprintf(shared.logFile, sizeof(shared.logFile), "%s", name);
  shared.logLines = rows;
  portEXIT_CRITICAL(&sharedMux);
  Serial.printf("[sd] log file %s (%lu rows)\n", name, static_cast<unsigned long>(rows));
}

void writeLogLine(const char* line) {
  if (!sdReady || !logPath[0]) return;
  File file = SD.open(logPath, FILE_APPEND);
  if (!file) {
    Serial.println("[sd] open failed, logging disabled");
    sdReady = false;
    portENTER_CRITICAL(&sharedMux);
    shared.sdOk = false;
    portEXIT_CRITICAL(&sharedMux);
    return;
  }
  // Exactly one header per file: only a file this append just created gets one.
  if (file.size() == 0) file.println(LOG_HEADER);
  file.println(line);
  file.close();

  portENTER_CRITICAL(&sharedMux);
  shared.logLines++;
  portEXIT_CRITICAL(&sharedMux);
}

void logPublish(JsonDocument& doc) {
  if (!mqtt.connected()) return;
  String out;
  serializeJson(doc, out);
  mqtt.publish(TOPIC_LOG, 0, false, out.c_str(), 0, false);
}

// Every log file on the card, with its size, plus the file this boot writes to.
void publishLogList() {
  JsonDocument doc;
  doc["type"] = "list";
  doc["sdOk"] = sdReady;
  const Shared s = snapshot();
  doc["current"] = s.logFile;
  doc["lines"] = s.logLines;
  JsonArray files = doc["files"].to<JsonArray>();
  if (sdReady) {
    File root = SD.open("/");
    if (root) {
      size_t count = 0;
      for (File entry = root.openNextFile(); entry && count < LOG_MAX_FILES;
           entry = root.openNextFile()) {
        const char* raw = entry.name();
        const char* base = raw[0] == '/' ? raw + 1 : raw;
        if (!entry.isDirectory() && logSafeName(base)) {
          JsonObject item = files.add<JsonObject>();
          item["name"] = base;
          item["size"] = entry.size();
          count++;
        }
      }
      root.close();
    }
  }
  logPublish(doc);
}

// One chunk of a file. The dashboard asks again with `next` until `eof`, which keeps
// every message small enough for MQTT no matter how long the log is.
void publishLogChunk(const char* name, uint32_t offset) {
  JsonDocument doc;
  doc["type"] = "chunk";
  doc["file"] = name;
  if (!sdReady || !logSafeName(name)) {
    doc["error"] = sdReady ? "bad name" : "no card";
    logPublish(doc);
    return;
  }

  char path[LOG_NAME_MAX + 1];
  snprintf(path, sizeof(path), "/%s", name);
  File file = SD.open(path, FILE_READ);
  if (!file) {
    doc["error"] = "open failed";
    logPublish(doc);
    return;
  }

  const uint32_t size = file.size();
  if (offset > size) offset = size;
  file.seek(offset);
  // Static, not stack: the worker task's 12 kB has the TLS handshake to spare for.
  static char buf[LOG_CHUNK + 1];
  const int n = file.read(reinterpret_cast<uint8_t*>(buf), LOG_CHUNK);
  file.close();

  const uint32_t got = n > 0 ? static_cast<uint32_t>(n) : 0;
  buf[got] = '\0';
  const uint32_t next = offset + got;
  doc["offset"] = offset;
  doc["next"] = next;
  doc["size"] = size;
  doc["eof"] = next >= size;
  doc["data"] = buf;
  logPublish(doc);
}

void deleteLogFile(const char* name) {
  JsonDocument doc;
  doc["type"] = "deleted";
  doc["file"] = name;
  bool ok = false;
  if (sdReady && logSafeName(name)) {
    char path[LOG_NAME_MAX + 1];
    snprintf(path, sizeof(path), "/%s", name);
    ok = SD.remove(path);
    Serial.printf("[sd] delete %s -> %d\n", name, ok ? 1 : 0);
  }
  doc["ok"] = ok;
  logPublish(doc);
  publishLogList();
}

// The dashboard shows this verbatim: the status code, whether it counted as delivered,
// and the body the server sent back. "Permission denied" is a real answer, so it is kept.
void recordFbResult(int code, const char* reply, const char* tag) {
  portENTER_CRITICAL(&sharedMux);
  shared.fbCode = code > 0 ? static_cast<uint32_t>(code) : 0;
  shared.fbAtMs = millis();
  shared.fbSent++;
  if (code >= 200 && code < 300) shared.fbOk++;
  snprintf(shared.fbMsg, sizeof(shared.fbMsg), "%s", reply ? reply : "");
  snprintf(shared.fbKind, sizeof(shared.fbKind), "%s", tag ? tag : "");
  snprintf(shared.fbVerdict, sizeof(shared.fbVerdict), "%s",
           echo::alertVerdictText(echo::classifyAlert(code)));
  shared.dirty = true;
  portEXIT_CRITICAL(&sharedMux);
}

// The host part of a URL, so a DNS failure can be told apart from a TLS failure.
void urlHost(const char* url, char* out, size_t size) {
  const char* p = strstr(url, "://");
  p = p ? p + 3 : url;
  size_t i = 0;
  while (p[i] && p[i] != '/' && p[i] != ':' && i + 1 < size) {
    out[i] = p[i];
    i++;
  }
  out[i] = '\0';
}

void postAlert(const char* body, const char* tag) {
  // Keep what we are about to send next to what comes back, so the dashboard can
  // answer "is our data right" instead of only "did the server answer".
  portENTER_CRITICAL(&sharedMux);
  snprintf(shared.fbBody, sizeof(shared.fbBody), "%s", body ? body : "");
  portEXIT_CRITICAL(&sharedMux);

  if (WiFi.status() != WL_CONNECTED) return recordFbResult(0, "no wifi", tag);
  const uint32_t freeHeap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  if (freeHeap < ALERT_MIN_FREE_HEAP) {
    // Say how much was left: "low heap" alone does not show how close it came.
    char msg[32];
    snprintf(msg, sizeof(msg), "low heap: %u B", static_cast<unsigned>(freeHeap));
    Serial.printf("[alert] skipped: %s\n", msg);
    return recordFbResult(0, msg, tag);
  }

  char url[ALERT_URL_MAX];
  portENTER_CRITICAL(&sharedMux);
  memcpy(url, shared.tuning.alertUrl, sizeof(url));
  portEXIT_CRITICAL(&sharedMux);

  // No pinned CA: the Firebase endpoint is Google-managed and its chain rotates.
  // Accepted trade-off, documented in README; pin a CA if the endpoint is fixed.
  WiFiClientSecure client;
  client.setInsecure();
  // Measured: this handshake peaks at ~51 kB, which is what the gate above screens for.
  // The timeout only bounds the attempt the gate lets through; the library default would
  // hold this worker far longer than a dashboard update should wait.
  client.setHandshakeTimeout(10);  // seconds
  HTTPClient http;
  http.setConnectTimeout(4000);
  http.setTimeout(6000);
  if (!http.begin(client, url)) {
    Serial.println("[alert] bad url");
    return recordFbResult(0, "bad url", tag);
  }
  http.addHeader("Content-Type", "application/json");
  const int code =
      http.PATCH(reinterpret_cast<uint8_t*>(const_cast<char*>(body)), strlen(body));
  // The dashboard shows this string verbatim, so keep it raw: the body the server
  // sent on a status line, or the transport error the client reported when there was
  // none. Truncation keeps the head, which is where the diagnosis lives.
  String reply;
  if (code > 0) {
    reply = http.getString();
    if (!reply.length()) reply = "(badan kosong)";
  } else {
    // HTTPClient flattens DNS, TLS and socket failures into one -1, which says nothing
    // about which leg broke. The mbedtls string names the real cause (a memory
    // allocation failure reads as such here), and the DNS probe rules name resolution
    // in or out.
    char host[80] = "";
    urlHost(url, host, sizeof(host));
    IPAddress resolved;
    const bool dnsOk = host[0] && WiFi.hostByName(host, resolved);
    char sslErr[80] = "";
    const int sslCode = client.lastError(sslErr, sizeof(sslErr));
    reply = String("gagal (") + code + "): ";
    reply += sslCode ? sslErr : http.errorToString(code);
    reply += dnsOk ? String(" [dns ok ") + resolved.toString() + "]"
                   : String(" [dns gagal ") + host + "]";
  }
  reply.replace("\n", " ");
  reply.replace("\r", " ");
  if (reply.length() > FB_MSG_MAX - 1) reply = reply.substring(0, FB_MSG_MAX - 1);
  // The largest free block matters as much as the total: the TLS buffers are ~16 kB
  // each, so a fragmented heap fails the handshake with plenty of bytes left over.
  Serial.printf("[fb] PATCH %s -> %d (%s) %s (heap %u big %u)\n", tag ? tag : "", code,
                echo::alertVerdictText(echo::classifyAlert(code)), reply.c_str(),
                static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
                static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
  recordFbResult(code, reply.c_str(), tag);
  http.end();
}

void workerTask(void*) {
  Job job;
  for (;;) {
    if (xQueueReceive(jobQueue, &job, portMAX_DELAY) != pdTRUE) continue;
    if (job.type == JobType::LogLine) {
      writeLogLine(job.text);
    } else if (job.type == JobType::ApDown) {
      dropSetupAp();
    } else if (job.type == JobType::LogList) {
      publishLogList();
    } else if (job.type == JobType::LogRead) {
      publishLogChunk(job.text, job.arg);
    } else if (job.type == JobType::LogDelete) {
      deleteLogFile(job.text);
    } else {
      postAlert(job.text, job.tag);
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
  doc["logFile"] = s.logFile;
  doc["alert"] = s.alertActive;
  doc["team"] = ECHO_TEAM;
  doc["fbCode"] = s.fbCode;
  doc["fbMsg"] = s.fbMsg;
  doc["fbKind"] = s.fbKind;
  doc["fbVerdict"] = s.fbVerdict;
  doc["fbSent"] = s.fbSent;
  doc["fbOk"] = s.fbOk;
  doc["fbAgeMs"] = s.fbAtMs ? millis() - s.fbAtMs : 0;
  doc["arm"] = s.arm;
  doc["grip"] = s.grip;
  doc["armPulse"] = s.armPulse;
  doc["gripPulse"] = s.gripPulse;
  doc["coasting"] = s.coastUntil != 0;
  doc["braking"] = s.brakeUntil != 0;
  tuningToJson(doc, s.tuning);
  doc["heap"] = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  doc["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  doc["drops"] = jobsDropped;

  String out;
  serializeJson(doc, out);
  mqtt.publish(TOPIC_TELEMETRY, 0, false, out.c_str(), 0, false);
}

// Exactly what this event's own reference sketch sends: one key, the column the panitia
// dashboard reads for the >=45 C event. Measured against a column-locked rule set on a
// database of the same shape, one extra key turns the whole PATCH into 401 Permission
// denied and the hotspot flag never lands; with open rules the extra keys are stored as
// junk beside the mission columns. The reading itself still goes out on MQTT (echo/alert
// and echo/telemetry) and to the SD log, so nothing is lost by keeping this body small.
void buildAlertBody(char* out, size_t size) {
  snprintf(out, size, "{\"hotspot\":true}");
}

void raiseAlert(const Shared& s) {
  JsonDocument doc;
  doc["device"] = "echo";
  putFloat(doc, "temperature", s.tObj);
  putFloat(doc, "ambient", s.tAmb);
  doc["threshold"] = s.tuning.thresholdC;
  if (s.rtcIso[0]) doc["rtc"] = s.rtcIso;
  doc["uptimeMs"] = millis();
  String out;
  serializeJson(doc, out);
  mqtt.publish(TOPIC_ALERT, 1, false, out.c_str(), 0, false);

  char body[JOB_TEXT_MAX];
  buildAlertBody(body, sizeof(body));
  enqueue(JobType::AlertPost, body, "alert");
}

// One PATCH per 45 degrees of arm travel, so the database shows the mission progress
// without the dashboard having to be open. Runs from loop(); the worker does the TLS.
void buildJointBody(char* out, size_t size, const Shared& s) {
  JsonDocument doc;
  doc["device"] = "echo";
  doc["team"] = ECHO_TEAM;
  doc["arm"] = s.arm;
  doc["grip"] = s.grip;
  doc["bucket"] = s.arm / REPORT_BUCKET_DEG;
  if (s.rtcIso[0]) doc["rtc"] = s.rtcIso;
  doc["uptimeMs"] = millis();
  serializeJson(doc, out, size);
}

void publishState() {
  if (!mqtt.connected()) return;
  const uint64_t entryUs = esp_timer_get_time();
  const uint32_t statusStart = micros();
  const String json = stateJson();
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
        // One time sync per session: the log timestamps and the RTC follow the real
        // clock again after every reconnect, without anyone pressing SYNC CLOCK.
        ntpArmed = true;
        ntpDeadlineMs = millis() + 30000;
        configTime(0, 0, "pool.ntp.org", "time.google.com");
        Serial.println("[mqtt] connected");
        mqtt.publish(TOPIC_AVAILABILITY, 1, true, "online");
      })
      .onDisconnect([](bool) {
        portENTER_CRITICAL(&sharedMux);
        shared.mqttConnected = false;
        portEXIT_CRITICAL(&sharedMux);
        ntpArmed = false;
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

// ---- wifi scan ------------------------------------------------------------
// WiFi.scanNetworks() blocks for ~2 s, which loop() cannot do, so only the async
// form is used and the result is polled here. Callers only raise a flag: the scan
// state is read and written exclusively by loop(), so a request that arrives while a
// poll is in flight cannot be mistaken for a finished sweep.

String wifiJson() {
  const Shared s = snapshot();
  const bool up = WiFi.status() == WL_CONNECTED;
  JsonDocument doc;
  doc["apMode"] = apMode;
  doc["staUp"] = up;
  doc["staSsid"] = staSsid;
  doc["apSsid"] = s.tuning.apSsid;
  doc["apOpen"] = s.tuning.apPass[0] == '\0';  // open AP: no password, join and go
  doc["apIp"] = apMode ? WiFi.softAPIP().toString() : String("");
  doc["apClients"] = apMode ? WiFi.softAPgetStationNum() : 0;
  doc["ip"] = up ? WiFi.localIP().toString() : (apMode ? WiFi.softAPIP().toString() : String(""));
  doc["rssi"] = up ? WiFi.RSSI() : 0;
  doc["scanning"] = scanRunning;
  doc["scanFailed"] = scanFailed;
  doc["mdns"] = mdnsStarted ? String(MDNS_HOST) + ".local" : "";
  // SSIDs only: a saved password never leaves the device.
  char known[WIFI_KNOWN_MAX][WIFI_SSID_MAX];
  const uint8_t knownCount = knownSsids(known);
  JsonArray saved = doc["known"].to<JsonArray>();
  for (uint8_t i = 0; i < knownCount; i++) saved.add(known[i]);
  JsonArray nets = doc["networks"].to<JsonArray>();
  if (scanReady && !scanFailed) {
    // The result stays until the next sweep, so callers may read it from another task.
    for (int i = 0; i < WiFi.scanComplete() && i < 24; i++) {
      JsonObject o = nets.add<JsonObject>();
      o["ssid"] = WiFi.SSID(i);
      o["rssi"] = WiFi.RSSI(i);
      o["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    }
  }

  String out;
  serializeJson(doc, out);
  return out;
}

String stateJson() {
  const String status = statusJson();
  const String wifi = wifiJson();
  // Both documents open with "{", so the payloads nest cleanly.
  String out;
  out.reserve(status.length() + wifi.length() + 2);
  out += status.substring(0, status.length() - 1);
  out += ",";
  out += wifi.substring(1);
  return out;
}

// Any task may ask for a scan; loop() performs it.
void requestWifiScan() { wifiScanRequest = true; }

void finishWifiScan(int16_t count) {
  scanRunning = false;
  scanFailed = count < 0;
  scanReady = true;
  Serial.printf("[wifi] scan %s, %d networks\n", scanFailed ? "failed" : "done",
                static_cast<int>(scanFailed ? 0 : count));
  if (mqtt.connected()) {
    // Retained: a dashboard that connects later still sees the last scan.
    mqtt.publish(TOPIC_WIFI, 1, true, wifiJson().c_str(), 0, false);
  }
  // Mark dirty so echo/state carries the result on its next heartbeat: the
  // dashboard subscribes to state and needs the wifi fields there, not only on
  // the separate echo/wifi topic that only fires on completion.
  portENTER_CRITICAL(&sharedMux);
  shared.dirty = true;
  portEXIT_CRITICAL(&sharedMux);
}

void beginWifiScan() {
  WiFi.scanDelete();
  scanReady = false;
  scanFailed = false;
  scanRunning = true;
  scanDeadlineMs = millis() + WIFI_SCAN_BUDGET_MS;
  // The async start returns WIFI_SCAN_RUNNING, a count when it already finished, or
  // WIFI_SCAN_FAILED (-2) when the driver refused to start.
  const int16_t rc = WiFi.scanNetworks(true, true);
  if (rc != WIFI_SCAN_RUNNING) finishWifiScan(rc);
}

void serviceWifiScan() {
  if (wifiScanRequest) {
    wifiScanRequest = false;
    if (!scanRunning) beginWifiScan();
  }
  if (!scanRunning) return;
  const int16_t rc = WiFi.scanComplete();
  if (rc == WIFI_SCAN_RUNNING) {
    // The driver's own timeout is 60 s; a UI tap must not sit on a spinner that long.
    if (static_cast<int32_t>(millis() - scanDeadlineMs) < 0) return;
    finishWifiScan(WIFI_SCAN_FAILED);
    return;
  }
  finishWifiScan(rc);
}

// Requests from HTTP or MQTT are parked in flags and carried out here, so the reply
// reaches the caller before the network or the chip goes away.
void serviceDeferred() {
  if (wifiJoinPending) {
    char ssid[WIFI_SSID_MAX];
    char pass[WIFI_PASS_MAX];
    portENTER_CRITICAL(&sharedMux);
    wifiJoinPending = false;
    memcpy(ssid, pendingSsid, sizeof(ssid));
    memcpy(pass, pendingPass, sizeof(pass));
    portEXIT_CRITICAL(&sharedMux);
    if (ssid[0]) {
      // A saved network may be joined with its SSID alone: the password is looked up on
      // the device, which is what lets one tap move the rover to a hidden network.
      if (!pass[0]) {
        char stored[WIFI_PASS_MAX];
        if (knownFindPass(ssid, stored, sizeof(stored))) {
          snprintf(pass, sizeof(pass), "%s", stored);
          Serial.printf("[wifi] %s is saved, using the stored password\n", ssid);
        }
      }
      snprintf(staSsid, sizeof(staSsid), "%s", ssid);
      snprintf(staPass, sizeof(staPass), "%s", pass);
      wifiSave();
      staLostSince = 0;
      // WiFi.begin() blocks, so the connect runs from serviceNetwork(); it also has to
      // wait for a scan in flight to finish.
      wifiReconnectPending = true;
      Serial.printf("[wifi] switching to %s\n", staSsid);
    }
  }

  if (wifiForgetPending) {
    char ssid[WIFI_SSID_MAX];
    portENTER_CRITICAL(&sharedMux);
    wifiForgetPending = false;
    memcpy(ssid, pendingForget, sizeof(ssid));
    portEXIT_CRITICAL(&sharedMux);
    if (knownForget(ssid)) {
      Serial.printf("[wifi] forgot %s\n", ssid);
      // Forgetting the network in use clears the active pair as well, so it is not
      // retried after a reboot. The running link stays up until it drops on its own.
      if (strcmp(ssid, staSsid) == 0) {
        staSsid[0] = '\0';
        staPass[0] = '\0';
        prefs.begin("echo", false);
        prefs.remove("ssid");
        prefs.remove("pass");
        prefs.end();
      }
      buildNetTries();
      netTryIdx = 0;
      // Retained, so the WiFi panel shows the new list whether or not it is open.
      if (mqtt.connected()) mqtt.publish(TOPIC_WIFI, 1, true, wifiJson().c_str(), 0, false);
      portENTER_CRITICAL(&sharedMux);
      shared.dirty = true;
      portEXIT_CRITICAL(&sharedMux);
    }
  }

  if (resetPending) {
    resetPending = false;
    resetInProgress = true;
    Serial.println("[sys] factory reset, clearing NVS");
    prefs.begin("echo", false);
    prefs.clear();
    prefs.end();
    // echo/config is retained on the broker, so overwrite it with the defaults first
    // or the old tuning comes straight back on the next connect.
    if (mqtt.connected()) {
      const Tuning def;
      JsonDocument doc;
      tuningToJson(doc, def);
      String out;
      serializeJson(doc, out);
      // Retained, so the old tuning cannot come back from the broker on the next
      // connect and undo the reset. publish() with async=false blocks until it is
      // handed to the socket, so the restart can follow immediately.
      mqtt.publish(TOPIC_CONFIG, 1, true, out.c_str(), 0, false);
    }
    rebootPending = true;
  }

  if (rebootPending) {
    rebootPending = false;
    Serial.println("[sys] rebooting");
    Serial.flush();
    delay(50);
    ESP.restart();
  }
}

void wifiBegin() {
  if (ECHO_WIFI_CHANNEL > 0) {
    WiFi.begin(staSsid, staPass, ECHO_WIFI_CHANNEL);
  } else {
    WiFi.begin(staSsid, staPass);
  }
}

void serviceNetwork() {
  const uint32_t now = millis();

  // A join takes effect here and nowhere else: WiFi.begin() blocks, and a scan in
  // flight must not be disturbed. Taking it before the connected check means the
  // button also works while the rover is still on the old network.
  if (wifiReconnectPending && !scanRunning) {
    wifiReconnectPending = false;
    buildNetTries();
    netTryIdx = 0;
    lastNetTryMs = now;
    wifiBegin();
    Serial.printf("[wifi] connecting to %s\n", staSsid);
    return;
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (!networkUp) {
      Serial.printf("[wifi] connected ip=%s\n", WiFi.localIP().toString().c_str());
      // Remember what worked, most recent first, so the next boot prefers it.
      knownRemember(staSsid, staPass);
    }
    networkUp = true;
    staUp = true;
    staLostSince = 0;
    // The join took: the setup AP has done its job, so it is turned off from the worker
    // task (a mode change here would block loop() and trip the watchdog). A join that
    // never lands leaves the AP running, so the dashboard stays reachable.
    if (apMode && !apDropQueued) {
      apDropQueued = true;
      enqueue(JobType::ApDown, "");
    }
    attachMqtt();
    return;
  }

  staUp = false;
  networkUp = false;
  if (!staConfigured()) return;
  if (staLostSince == 0) {
    staLostSince = now;
    netTryIdx = 0;  // a fresh outage starts from the active credentials again
    lastNetTryMs = now;
  }

  // First failure of this outage: raise the setup AP so a phone can connect and
  // point the device at the right network, and print its credentials once.
  if (!apMode) {
    raiseSetupAp();
  }

  // One sweep of the saved networks per outage, one every 5 s: a network whose password
  // changed does not strand the rover while another known one is in range. Once the list
  // runs out the setup AP is the resting state; nothing retries and nothing reboots.
  if (!scanRunning && netTryIdx + 1 < netTryCount && now - lastNetTryMs >= WIFI_RETRY_MS) {
    netTryIdx++;
    lastNetTryMs = now;
    snprintf(staSsid, sizeof(staSsid), "%s", netTries[netTryIdx].ssid);
    snprintf(staPass, sizeof(staPass), "%s", netTries[netTryIdx].pass);
    wifiBegin();
    Serial.printf("[wifi] trying saved network %s\n", staSsid);
  }
}

// ---- periodic work --------------------------------------------------------

void ramp() {
  const uint32_t now = millis();

  int stepPwm;
  int brake;
  uint32_t interval;
  portENTER_CRITICAL(&sharedMux);
  stepPwm = shared.tuning.rampStepPwm;
  brake = shared.tuning.brakePct;
  interval = shared.tuning.rampMs;
  portEXIT_CRITICAL(&sharedMux);

  // The ramp runs in percent while the knob is in 8-bit PWM counts, so convert:
  // 5 counts is about 2% of the duty range, and the driver sees an even climb.
  int step = (stepPwm * 100 + 127) / 255;
  if (step < 1) step = 1;

  if (now - lastRampMs < interval) return;
  lastRampMs = now;

  echo::Motors next;
  bool changed = false;
  bool force = false;
  portENTER_CRITICAL(&sharedMux);
  if (shared.coastUntil != 0 && static_cast<int32_t>(now - shared.coastUntil) >= 0) {
    // The glide window closed: brake by driving the wheels the other way instead of
    // just cutting the drive. The counter value is applied in one go because ramping
    // toward it spends most of the window crossing zero, which is not a brake.
    shared.coastUntil = 0;
    const echo::Motors counter = echo::brakeTargetFor(shared.actual, shared.tuning.brakePct);
    if (shared.tuning.brakeMs > 0 && (counter.left || counter.right)) {
      shared.brakeTarget = counter;
      shared.brakeUntil = now + shared.tuning.brakeMs;
      shared.target = counter;
      shared.actual = counter;
      next = counter;
      force = true;
    } else {
      shared.target = {0, 0};
    }
    memcpy(shared.move, "stop", 5);
    shared.dirty = true;
  }
  if (shared.brakeUntil != 0 && static_cast<int32_t>(now - shared.brakeUntil) >= 0) {
    // Counter-drive finished: the ramp brings the wheels back to zero.
    shared.brakeUntil = 0;
    shared.target = {0, 0};
    shared.dirty = true;
  }
  if (!force) {
    const int leftStep = echo::decelStep(shared.actual.left, shared.target.left, step, brake);
    const int rightStep = echo::decelStep(shared.actual.right, shared.target.right, step, brake);
    next.left = echo::stepToward(shared.actual.left, shared.target.left, leftStep);
    next.right = echo::stepToward(shared.actual.right, shared.target.right, rightStep);
    if (next.left != shared.actual.left || next.right != shared.actual.right) {
      shared.actual = next;
      changed = true;
    }
  }
  portEXIT_CRITICAL(&sharedMux);

  if (changed || force) driveMotors(next);
}

void safetyStop() {
  portENTER_CRITICAL(&sharedMux);
  const bool moving = shared.target.left != 0 || shared.target.right != 0;
  if (moving && echo::commandExpired(millis(), shared.lastCommand, shared.tuning.cmdTimeoutMs)) {
    shared.target = {0, 0};
    shared.coastUntil = 0;  // fail-safe: no glide after a lost link
    shared.brakeUntil = 0;  // and no reverse pulse either
    memcpy(shared.move, "stop", 5);
    shared.dirty = true;  // act once: target is already zero on the next pass
  }
  portEXIT_CRITICAL(&sharedMux);
}

void serviceServos() {
  int arm, grip, armMin, armMax, gripMin, gripMax;
  portENTER_CRITICAL(&sharedMux);
  arm = shared.arm;
  grip = shared.grip;
  armMin = shared.tuning.armMinUs;
  armMax = shared.tuning.armMaxUs;
  gripMin = shared.tuning.gripMinUs;
  gripMax = shared.tuning.gripMaxUs;
  portEXIT_CRITICAL(&sharedMux);

  if (arm != servoArmApplied || armMin != servoArmMinUs || armMax != servoArmMaxUs) {
    const int pulse = writeServo(PIN_SERVO_ARM, arm, echo::ARM_HARD_MAX_DEG, armMin, armMax);
    portENTER_CRITICAL(&sharedMux);
    shared.armPulse = pulse;
    portEXIT_CRITICAL(&sharedMux);
    servoArmApplied = arm;
    servoArmMinUs = armMin;
    servoArmMaxUs = armMax;
  }
  if (grip != servoGripApplied || gripMin != servoGripMinUs || gripMax != servoGripMaxUs) {
    const int pulse = writeServo(PIN_SERVO_GRIP, grip, echo::GRIP_HARD_MAX_DEG, gripMin, gripMax);
    portENTER_CRITICAL(&sharedMux);
    shared.gripPulse = pulse;
    portEXIT_CRITICAL(&sharedMux);
    servoGripApplied = grip;
    servoGripMinUs = gripMin;
    servoGripMaxUs = gripMax;
  }
}

// Motor clock, motor resolution, duty ceiling and servo clock are adjustable from the
// Setup panel. LEDC takes frequency and resolution together, so a change reprograms the
// channels and rewrites the outputs: the duty scale itself moves with the resolution.
void servicePwm() {
  uint32_t motorHz, servoHz;
  uint8_t bits;
  int dutyPct;
  portENTER_CRITICAL(&sharedMux);
  motorHz = shared.tuning.motorHz;
  bits = shared.tuning.motorBits;
  dutyPct = shared.tuning.motorDutyPct;
  servoHz = shared.tuning.servoHz;
  portEXIT_CRITICAL(&sharedMux);

  if (motorHz == pwmApplied.motorHz && bits == pwmApplied.motorBits &&
      servoHz == pwmApplied.servoHz && dutyPct == pwmApplied.dutyPct) {
    return;
  }
  pwmApplied.motorHz = motorHz;
  pwmApplied.motorBits = bits;
  pwmApplied.servoHz = servoHz;
  pwmApplied.dutyPct = dutyPct;
  pwm.bits = bits;
  pwm.dutyPct = dutyPct;

  ledcChangeFrequency(PIN_ENA, motorHz, bits);
  ledcChangeFrequency(PIN_ENB, motorHz, bits);
  ledcChangeFrequency(PIN_SERVO_ARM, servoHz, SERVO_BITS);
  ledcChangeFrequency(PIN_SERVO_GRIP, servoHz, SERVO_BITS);
  // Both duty scales changed, so every output is rewritten at the new one.
  const Shared cfg = snapshot();
  driveMotors(cfg.actual);
  servoArmApplied = -1;
  servoGripApplied = -1;
  Serial.printf("[pwm] motor %lu Hz/%u bit duty %d%%, servo %lu Hz\n",
                static_cast<unsigned long>(motorHz), bits, dutyPct,
                static_cast<unsigned long>(servoHz));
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

// Applies whatever SNTP returned when a session came up. The epoch lands in
// pendingEpoch so the DS3231 write happens on loop() with the rest of the I2C traffic.
void serviceTimeSync() {
  if (!ntpArmed) return;
  const time_t epoch = time(nullptr);
  if (epoch > 1600000000) {
    ntpArmed = false;
    portENTER_CRITICAL(&sharedMux);
    shared.pendingEpoch = static_cast<uint32_t>(epoch);
    portEXIT_CRITICAL(&sharedMux);
    Serial.printf("[ntp] %lu\n", static_cast<unsigned long>(epoch));
    return;
  }
  if (static_cast<int32_t>(millis() - ntpDeadlineMs) >= 0) {
    ntpArmed = false;
    Serial.println("[ntp] no answer, clock left to the dashboard");
  }
}

void serviceSensors() {
  const Shared cfg = snapshot();
  const uint32_t now = millis();
  if (now - lastSampleMs < cfg.tuning.telemetryMs) return;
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
                     echo::crossedThreshold(tObj, cfg.tuning.thresholdC, THRESHOLD_HYSTERESIS_C,
                                            alertLatched);

  portENTER_CRITICAL(&sharedMux);
  shared.tObj = tObj;
  shared.tAmb = tAmb;
  memcpy(shared.rtcIso, rtcIso, sizeof(rtcIso));
  shared.rtcOk = rtcOk;
  shared.i2cOk = i2cOk;
  shared.alertActive = alertLatched;
  portEXIT_CRITICAL(&sharedMux);

  if (alert && cfg.tuning.alertEnabled) {
    // The threshold can sit above the limit for hours; a cooldown keeps one noisy
    // sensor from burning the Firebase quota.
    if (lastAlertMs == 0 || now - lastAlertMs >= cfg.tuning.alertCooldownMs) {
      lastAlertMs = now;
      Serial.printf("[alert] %.2f C >= %.2f C\n", tObj, cfg.tuning.thresholdC);
      raiseAlert(snapshot());
    }
  }

  if (cfg.tuning.logEnabled && sdReady && logPath[0] && now - lastLogMs >= cfg.tuning.logMs) {
    lastLogMs = now;
    char line[JOB_TEXT_MAX];
    // ISO-8601 first, so a row reads like a timestamp anywhere; an empty field means
    // the sensor had no reading at that moment.
    char tObjText[10];
    char tAmbText[10];
    if (isnan(tObj)) tObjText[0] = '\0';
    else snprintf(tObjText, sizeof(tObjText), "%.2f", tObj);
    if (isnan(tAmb)) tAmbText[0] = '\0';
    else snprintf(tAmbText, sizeof(tAmbText), "%.2f", tAmb);
    snprintf(line, sizeof(line), "%s,%s,%s,%s,%d,%d,%d,%d", rtcOk ? rtcIso : "", tObjText,
             tAmbText, cfg.move, cfg.speed, cfg.arm, cfg.grip, alertLatched ? 1 : 0);
    enqueue(JobType::LogLine, line);
  }

  publishTelemetry();
}

// Firebase auto-report: one PATCH each time the arm crosses a 45 degree bucket.
// loop() only queues it, so a slow TLS handshake never delays the drive loop.
void serviceReport() {
  const Shared s = snapshot();
  if (!s.tuning.autoReport) {
    lastReportBucket = -1;
    return;
  }
  const int bucket = s.arm / REPORT_BUCKET_DEG;
  if (bucket == lastReportBucket) return;
  lastReportBucket = bucket;
  char body[JOB_TEXT_MAX];
  buildJointBody(body, sizeof(body), s);
  Serial.printf("[fb] arm %d deg, bucket %d\n", s.arm, bucket);
  enqueue(JobType::AlertPost, body, "joint");
}

}  // namespace

void setup() {
  Serial.begin(115200);

  // Before anything network-related: the AP name/password and the STA reboot grace
  // period live in Tuning, and the boot WiFi path reads them.
  loadConfig();
  wifiLoad();
  knownPromoteFirst();  // a cleared active pair falls back to the last saved network
  buildNetTries();

  for (uint8_t pin : {PIN_IN1, PIN_IN2, PIN_IN3, PIN_IN4}) pinMode(pin, OUTPUT);
  ledcAttach(PIN_ENA, PWM_HZ, PWM_BITS);
  ledcAttach(PIN_ENB, PWM_HZ, PWM_BITS);
  driveMotors({0, 0});

  // Servos share the LEDC peripheral with the motors but need their own 50 Hz timer.
  ledcAttach(PIN_SERVO_ARM, SERVO_HZ, SERVO_BITS);
  ledcAttach(PIN_SERVO_GRIP, SERVO_HZ, SERVO_BITS);
  // Dead-reckon the start pose with the default span; serviceServos() re-drives the
  // joints with the NVS trim on the first loop pass.
  writeServo(PIN_SERVO_ARM, shared.arm, echo::ARM_HARD_MAX_DEG, ARM_MIN_US_DEFAULT,
             ARM_MAX_US_DEFAULT);
  writeServo(PIN_SERVO_GRIP, shared.grip, echo::GRIP_HARD_MAX_DEG, GRIP_MIN_US_DEFAULT,
             GRIP_MAX_US_DEFAULT);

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
  // Pick this boot's file before anything can log: logDDMMYYYYNN.csv.
  logOpenBoot();

  jobQueue = xQueueCreate(LOG_QUEUE_DEPTH, sizeof(Job));
  // 12 kB: the mbedTLS handshake in postAlert needs real stack headroom.
  xTaskCreatePinnedToCore(workerTask, "echo-worker", 12288, nullptr, 1, nullptr, 0);

  // WiFi mode is fixed at boot: switching STA<->AP at runtime blocks the loop task and
  // trips TG1WDT_SYS_RESET. The boot attempt below is the one place allowed to wait.
  if (staConfigured()) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.setSleep(false);  // modem sleep adds 100-500 ms per packet; measured p50 was ~1 s
    Serial.printf("[wifi] connecting to %s\n", staSsid);
    wifiBegin();
    const uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_CONNECT_WAIT_MS) delay(10);
    if (WiFi.status() == WL_CONNECTED) {
      networkUp = true;
      staUp = true;
      Serial.printf("[wifi] connected ip=%s\n", WiFi.localIP().toString().c_str());
    } else {
      // The boot attempt spent the one try for the active credentials; serviceNetwork()
      // walks the rest of the saved list from here.
      raiseSetupAp();
    }
  } else {
    apMode = true;
    WiFi.mode(WIFI_AP);
    apStart();
    networkUp = true;
  }

  lastLoopUs = micros();

  // Routes are registered up front; PsychicHttp only binds the socket in begin().
  server.on("/api/status", HTTP_GET, onStatus);
  server.on("/api/cmd", HTTP_POST, onCommand);
  server.on("/api/wifi/scan", HTTP_GET, onWifiScan);
  server.on("/api/wifi/scan", HTTP_POST, onWifiScanStart);
  server.on("/api/wifi/status", HTTP_GET, onWifiStatus);
  server.on("/api/wifi", HTTP_POST, onWifiJoin);
  server.on("/api/reboot", HTTP_POST, onReboot);
  server.on("/api/reset", HTTP_POST, onReset);
}

void loop() {
  const uint32_t nowUs = micros();
  const uint32_t gapUs = nowUs - lastLoopUs;
  lastLoopUs = nowUs;
  loopPeriodUs = loopPeriodUs ? (loopPeriodUs * 7 + gapUs) / 8 : gapUs;  // smoothed period
  if (gapUs > loopMaxGapUs) loopMaxGapUs = gapUs;
  if (gapUs > loopMaxGapProbeUs) loopMaxGapProbeUs = gapUs;

  serviceNetwork();
  serviceWifiScan();
  startServerOnce();
  serviceClock();
  serviceTimeSync();
  servicePwm();
  safetyStop();
  ramp();
  serviceServos();
  serviceSensors();
  serviceReport();
  serviceDeferred();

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
