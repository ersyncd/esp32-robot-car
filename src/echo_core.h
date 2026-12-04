// Pure control logic: no Arduino, no millis(), so it can be unit-tested on the host.
#pragma once
#include <stdint.h>
#include <string.h>

namespace echo {

struct Motors {
  int left = 0;   // -100..100
  int right = 0;  // -100..100
};

inline int clampPercent(int value) { return value < 0 ? 0 : (value > 100 ? 100 : value); }

// Differential mixing: speed is the throttle magnitude (0..100), direction picks the sides.
inline Motors mixMove(const char* move, int speed) {
  const int s = clampPercent(speed);
  if (move && strcmp(move, "fwd") == 0) return {s, s};
  if (move && strcmp(move, "back") == 0) return {-s, -s};
  if (move && strcmp(move, "left") == 0) return {-s, s};
  if (move && strcmp(move, "right") == 0) return {s, -s};
  return {0, 0};
}

inline int clampSigned100(int value) {
  return value < -100 ? -100 : (value > 100 ? 100 : value);
}

// The turn knob is a signed multiplier in percent, so it can reach past the outer
// wheel's speed in either direction.
constexpr int TURN_GAIN_LIMIT = 300;

// Skid-steer drive from a joystick. throttle/steer are -100..100 (steer > 0 is right).
// The throttle is the main speed: it drives straight runs and the outer wheel of a
// turn. turnGain is the inner wheel as a signed percentage of that speed, the same at
// every speed:
//   0    the inner wheel stops (the rover pivots around it)
//   +100 matches the outer wheel (no curve at all)
//   >100 outruns it, so the rover curves the other way
//   <0   counter-rotates, the tightest pivot
// Only the sign of steer selects the side, so a turn asked for at 40% turns exactly
// as wide as the same turn at 100%.
inline Motors mixDrive(int throttle, int steer, int turnGain) {
  const int t = clampSigned100(throttle);
  const int s = clampSigned100(steer);
  const int gain = turnGain < -TURN_GAIN_LIMIT ? -TURN_GAIN_LIMIT
                   : (turnGain > TURN_GAIN_LIMIT ? TURN_GAIN_LIMIT : turnGain);
  const int magnitude = s < 0 ? -s : s;

  if (magnitude == 0) return {t, t};

  // Steering with no throttle pivots in place: the outer wheel runs at the steer
  // magnitude, which the dashboard already scaled by the main speed.
  const int outer = t != 0 ? t : magnitude;
  // Left unclamped on purpose: the knob is a multiplier, and an inner wheel faster
  // than the outer one is the point. The PWM layer saturates the duty the driver sees.
  const int inner = (outer * gain) / 100;
  if (s > 0) return {outer, inner};  // right turn: the left wheel is the outer one
  return {inner, outer};
}

// Ramps one motor toward its target by at most maxStep, so PWM never jumps full scale.
inline int stepToward(int current, int target, int maxStep) {
  if (target > current + maxStep) return current + maxStep;
  if (target < current - maxStep) return current - maxStep;
  return target;
}

// True when the wheel is slowing down, stopping, or reversing direction.
inline bool isBraking(int current, int target) {
  if (current == 0) return false;
  if (target == 0) return true;
  if ((current > 0) != (target > 0)) return true;
  const int now = current < 0 ? -current : current;
  const int want = target < 0 ? -target : target;
  return want < now;
}

// Slowing uses the brake strength; speeding up keeps the gentler acceleration step.
// brakePct is percent per ramp tick; 0 leaves the normal ramp step in charge.
inline int decelStep(int current, int target, int rampStep, int brakePct) {
  const int brake = brakePct < 0 ? 0 : (brakePct > 100 ? 100 : brakePct);
  return isBraking(current, target) && brake > rampStep ? brake : rampStep;
}

// Hold-to-drive: firmware stops the motors when no command arrived inside the window.
inline bool commandExpired(uint32_t now, uint32_t lastCommand, uint32_t timeoutMs) {
  return (now - lastCommand) >= timeoutMs;
}

// Reverse pulse for the active brake. Letting the PWM fall to zero only stops
// driving: the wheels keep their momentum and the rover coasts. Driving the other
// way for a short window kills that momentum, so brakePct is the counter-drive
// magnitude as a percentage of the speed at release.
inline Motors brakeTargetFor(const Motors& atRelease, int brakePct) {
  const int pct = brakePct < 0 ? 0 : (brakePct > 100 ? 100 : brakePct);
  if (pct == 0) return {0, 0};
  const int left = atRelease.left;
  const int right = atRelease.right;
  const int leftMag = left < 0 ? -left : left;
  const int rightMag = right < 0 ? -right : right;
  const int leftDrive = (leftMag * pct) / 100;
  const int rightDrive = (rightMag * pct) / 100;
  return {left > 0 ? -leftDrive : (left < 0 ? leftDrive : 0),
          right > 0 ? -rightDrive : (right < 0 ? rightDrive : 0)};
}

// The two servo joints. MG995 accepts 500-2500 us. ARM sweeps 0 (down) to 180
// (up). GRIP runs 0 (open) to GRIP_HARD_MAX_DEG (closed): 70 is the mechanical
// stop, so the value is locked there and a bad command cannot drive it past its
// travel. That is the ceiling; the operating limit is separate so the claw can
// be brought up gently.
constexpr int ARM_HARD_MAX_DEG = 180;
constexpr int GRIP_HARD_MAX_DEG = 70;
constexpr int SERVO_MIN_US = 500;
constexpr int SERVO_MAX_US = 2500;

inline int clampJoint(int deg, int maxDeg) {
  return deg < 0 ? 0 : (deg > maxDeg ? maxDeg : deg);
}

inline int clampArm(int deg) { return clampJoint(deg, ARM_HARD_MAX_DEG); }
inline int clampGrip(int deg) { return clampJoint(deg, GRIP_HARD_MAX_DEG); }

// Degrees -> pulse over an explicit span. The grip linkage reaches its stop well
// before 2500 us, so each joint carries its own endpoints: spreading 0-70 over the
// full span would drive the claw past its mechanical stop.
inline int servoPulseUsSpan(int deg, int maxDeg, int minUs, int maxUs) {
  if (maxDeg <= 0) return minUs;
  const int clamped = clampJoint(deg, maxDeg);
  return minUs + (clamped * (maxUs - minUs)) / maxDeg;
}

inline int servoPulseUs(int deg, int minUs = SERVO_MIN_US, int maxUs = SERVO_MAX_US) {
  return servoPulseUsSpan(deg, ARM_HARD_MAX_DEG, minUs, maxUs);
}

// Duty for an LEDC channel at 50 Hz (20 ms period). Default maxDuty is 16-bit.
inline uint32_t servoDuty(int pulseUs, uint32_t maxDuty = 65535u) {
  return (static_cast<uint32_t>(pulseUs) * maxDuty) / 20000u;
}

// Edge-triggered threshold alarm with hysteresis. `latched` must start false and
// stays true until the reading drops below threshold - hysteresis, so a noisy
// sensor sitting on the threshold fires once instead of on every sample.
inline bool crossedThreshold(float current, float threshold, float hysteresis, bool& latched) {
  if (latched) {
    if (current < threshold - hysteresis) latched = false;
    return false;
  }
  if (current >= threshold) {
    latched = true;
    return true;
  }
  return false;
}

// What an HTTP status from the alert PATCH means. 2xx accepted, 401/403 delivered but
// not allowed, 5xx the server failed, anything else (and a non-positive code, which is
// a transport failure before a status existed) rejected the request.
enum class AlertVerdict : uint8_t { Ok, Denied, Rejected, ServerError, Transport };

inline AlertVerdict classifyAlert(int code) {
  if (code <= 0) return AlertVerdict::Transport;
  if (code >= 200 && code < 300) return AlertVerdict::Ok;
  if (code == 401 || code == 403) return AlertVerdict::Denied;
  if (code >= 500) return AlertVerdict::ServerError;
  return AlertVerdict::Rejected;
}

inline const char* alertVerdictText(AlertVerdict verdict) {
  switch (verdict) {
    case AlertVerdict::Ok: return "diterima";
    case AlertVerdict::Denied: return "ditolak";
    case AlertVerdict::Rejected: return "permintaan salah";
    case AlertVerdict::ServerError: return "error server";
    default: return "gagal kirim";
  }
}

}  // namespace echo
