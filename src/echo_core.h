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

}  // namespace echo
