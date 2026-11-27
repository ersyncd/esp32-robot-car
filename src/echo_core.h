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

// Skid-steer drive from a joystick. throttle/steer are -100..100 (steer > 0 is right).
// innerPct is the inner wheel's speed as a percentage of the outer wheel's: 0 stops
// it (pivot), 100 keeps both equal (gentle arc), above 100 lets it outrun the outer.
inline Motors mixDrive(int throttle, int steer, int innerPct) {
  const int t = clampSigned100(throttle);
  const int s = clampSigned100(steer);
  const int gain = innerPct < 0 ? 0 : (innerPct > 200 ? 200 : innerPct);
  const int magnitude = s < 0 ? -s : s;

  if (t == 0) {
    // Steering alone pivots: the outer side turns, the inner side follows the gain.
    if (magnitude == 0) return {0, 0};
    const int inner = (magnitude * gain) / 100;
    return s > 0 ? Motors{magnitude, -inner} : Motors{-inner, magnitude};
  }

  // Blend from equal speeds at centre stick to the configured gain at full lock.
  const int effective = 100 + ((gain - 100) * magnitude) / 100;
  const int inner = (t * effective) / 100;
  if (s > 0) return {t, inner};  // right turn: the left wheel is the outer one
  if (s < 0) return {inner, t};
  return {t, t};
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

// The two servo joints. MG995 accepts 500-2500 us. ARM sweeps 0 (down) to 180
// (up). GRIP runs 0 (open) to 70 (closed): 70 is the mechanical stop, so the
// value is locked there and a bad command cannot drive it past its travel.
constexpr int ARM_MAX_DEG = 180;
constexpr int GRIP_MAX_DEG = 70;

inline int clampArm(int deg) { return deg < 0 ? 0 : (deg > ARM_MAX_DEG ? ARM_MAX_DEG : deg); }
inline int clampGrip(int deg) { return deg < 0 ? 0 : (deg > GRIP_MAX_DEG ? GRIP_MAX_DEG : deg); }

// Each joint spreads its own value range over the full pulse span, so the 0-70
// grip keeps the same mechanical resolution as the 0-180 arm.
inline int servoPulseUsSpan(int deg, int maxDeg, int minUs = 500, int maxUs = 2500) {
  const int clamped = deg < 0 ? 0 : (deg > maxDeg ? maxDeg : deg);
  return minUs + (clamped * (maxUs - minUs)) / maxDeg;
}

inline int servoPulseUs(int deg, int minUs = 500, int maxUs = 2500) {
  return servoPulseUsSpan(deg, ARM_MAX_DEG, minUs, maxUs);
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

}  // namespace echo
