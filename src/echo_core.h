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

// Ramps one motor toward its target by at most maxStep, so PWM never jumps full scale.
inline int stepToward(int current, int target, int maxStep) {
  if (target > current + maxStep) return current + maxStep;
  if (target < current - maxStep) return current - maxStep;
  return target;
}

// Hold-to-drive: firmware stops the motors when no command arrived inside the window.
inline bool commandExpired(uint32_t now, uint32_t lastCommand, uint32_t timeoutMs) {
  return (now - lastCommand) >= timeoutMs;
}

// Servos: MG995 accepts 500-2500 us, 1500 us is centre.
inline int clampAngle(int deg) { return deg < 0 ? 0 : (deg > 180 ? 180 : deg); }

inline int servoPulseUs(int deg, int minUs = 500, int maxUs = 2500) {
  return minUs + (clampAngle(deg) * (maxUs - minUs)) / 180;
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
