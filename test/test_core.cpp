#include <cassert>
#include <cstdio>
#include <cstring>

#include "../src/echo_core.h"

using namespace echo;

static void test_mix_directions() {
  const Motors fwd = mixMove("fwd", 70);
  assert(fwd.left == 70 && fwd.right == 70);
  const Motors back = mixMove("back", 70);
  assert(back.left == -70 && back.right == -70);
  const Motors left = mixMove("left", 70);
  assert(left.left == -70 && left.right == 70);
  const Motors right = mixMove("right", 70);
  assert(right.left == 70 && right.right == -70);
  const Motors stop = mixMove("stop", 70);
  assert(stop.left == 0 && stop.right == 0);
  const Motors unknown = mixMove("nonsense", 70);
  assert(unknown.left == 0 && unknown.right == 0);
  const Motors nullMove = mixMove(nullptr, 70);
  assert(nullMove.left == 0 && nullMove.right == 0);
}

static void test_speed_clamped() {
  assert(mixMove("fwd", 250).left == 100);
  assert(mixMove("fwd", -40).left == 0);
  assert(clampPercent(150) == 100 && clampPercent(-1) == 0 && clampPercent(45) == 45);
}

static void test_mix_drive() {
  // Centre stick: straight at the throttle.
  const Motors straight = mixDrive(70, 0, 30);
  assert(straight.left == 70 && straight.right == 70);
  // Full lock right with the inner wheel stopped: pivot around the right side.
  const Motors pivotRight = mixDrive(70, 100, 0);
  assert(pivotRight.left == 70 && pivotRight.right == 0);
  // Half gain: inner wheel at half the outer speed.
  const Motors half = mixDrive(70, 100, 50);
  assert(half.left == 70 && half.right == 35);
  const Motors halfLeft = mixDrive(70, -100, 50);
  assert(halfLeft.left == 35 && halfLeft.right == 70);
  // Gain above 100 lets the inner wheel outrun the outer.
  const Motors wide = mixDrive(70, 100, 200);
  assert(wide.left == 70 && wide.right == 140);
  // The throttle is the outer wheel and turnGain is the ratio, at every speed:
  // a narrower stick push changes nothing, and 40% turns with the same ratio as 100%.
  const Motors partialSteer = mixDrive(80, 50, 50);
  assert(partialSteer.left == 80 && partialSteer.right == 40);
  const Motors slowTurn = mixDrive(40, 100, 50);
  assert(slowTurn.left == 40 && slowTurn.right == 20);
  // The signed gain is the inner wheel: 0 stops it (pivot), 100 matches the outer
  // (straight), a negative value counter-rotates for the tightest spin in place.
  const Motors pivotStop = mixDrive(0, 100, 0);
  assert(pivotStop.left == 100 && pivotStop.right == 0);
  const Motors pivotStraight = mixDrive(0, 100, 100);
  assert(pivotStraight.left == 100 && pivotStraight.right == 100);
  const Motors spin = mixDrive(0, 100, -100);
  assert(spin.left == 100 && spin.right == -100);
  const Motors spinHalf = mixDrive(0, -80, 50);
  assert(spinHalf.left == 40 && spinHalf.right == 80);
  // Reverse keeps the curve direction.
  const Motors rev = mixDrive(-60, 100, 50);
  assert(rev.left == -60 && rev.right == -30);
  // Out-of-range inputs clamp.
  const Motors clamped = mixDrive(250, 0, -20);
  assert(clamped.left == 100 && clamped.right == 100);
}

static void test_ramp_limits_step() {
  assert(stepToward(0, 100, 15) == 15);
  assert(stepToward(15, 100, 15) == 30);
  assert(stepToward(95, 100, 15) == 100);
  assert(stepToward(-95, -100, 15) == -100);
  assert(stepToward(50, 50, 15) == 50);
}

static void test_brake_step() {
  // Releasing the throttle brakes harder than the acceleration ramp.
  assert(decelStep(80, 0, 25, 60) == 60);
  assert(decelStep(-80, 0, 25, 60) == 60);
  // Zero brake strength falls back to the normal ramp.
  assert(decelStep(80, 0, 25, 0) == 25);
  // Slowing to a smaller same-sign target also brakes.
  assert(decelStep(100, 20, 25, 30) == 30);
  // Reversing direction is braking.
  assert(decelStep(20, -20, 25, 60) == 60);
  // Speeding up keeps the acceleration step even with a strong brake setting.
  assert(decelStep(20, 100, 25, 60) == 25);
  assert(decelStep(0, 100, 25, 60) == 25);
  // Out-of-range brake strength clamps.
  assert(decelStep(100, 0, 25, 250) == 100);
  assert(decelStep(100, 0, 25, -10) == 25);
  assert(isBraking(50, 0));
  assert(isBraking(50, 30));
  assert(isBraking(-50, 0));
  assert(isBraking(-30, 30));
  assert(!isBraking(30, 50));
  assert(!isBraking(0, 100));
  assert(!isBraking(0, -100));
}

static void test_command_timeout() {
  assert(!commandExpired(1000, 900, 1500));
  assert(commandExpired(2400, 900, 1500));
  // millis() wraps: a command from just before the wrap must still be honoured.
  assert(!commandExpired(100, 4294967000u, 1500));
}

static void test_servo_mapping() {
  // ARM travels 0 (down) to 180 (up).
  assert(clampArm(-20) == 0);
  assert(clampArm(200) == 180);
  assert(clampArm(90) == 90);
  assert(servoPulseUs(0) == 500);
  assert(servoPulseUs(180) == 2500);
  assert(servoPulseUs(90) == 1500);
  // Out-of-range angles clamp before mapping.
  assert(servoPulseUs(999) == 2500);
  // GRIP is locked to 0 (open) .. 70 (closed); 70 is the mechanical stop.
  assert(clampGrip(-5) == 0);
  assert(clampGrip(70) == 70);
  assert(clampGrip(71) == 70);
  assert(clampGrip(500) == 70);
  // The operating limit is a setting: the caller clamps to it, the hard ceiling
  // stays 70 so nothing can travel further even with a bad setting.
  assert(clampJoint(45, 30) == 30);
  assert(clampJoint(-1, 30) == 0);
  assert(clampJoint(45, 90) == 45);
  // GRIP carries its own pulse span: 0..70 -> 500..1300 us. Spreading it over the
  // full 2500 us is what drove the claw into its mechanical stop.
  assert(servoPulseUsSpan(0, 70, 500, 1300) == 500);
  assert(servoPulseUsSpan(30, 70, 500, 1300) == 842);
  assert(servoPulseUsSpan(35, 70, 500, 1300) == 900);
  assert(servoPulseUsSpan(70, 70, 500, 1300) == 1300);
  assert(servoPulseUsSpan(999, 70, 500, 1300) == 1300);
  assert(servoPulseUsSpan(-3, 70, 500, 1300) == 500);
  // A degenerate span must not divide by zero.
  assert(servoPulseUsSpan(10, 0, 500, 1300) == 500);
  // 1500 us of a 20 ms period is 7.5 % of a 16-bit range.
  assert(servoDuty(1500) == 4915);
  assert(servoDuty(0) == 0);
  assert(servoDuty(20000) == 65535);
}

static void test_brake_target() {
  // Counter-drive is proportional to the speed at release and flips the sign.
  const Motors both = brakeTargetFor({60, 60}, 60);
  assert(both.left == -36 && both.right == -36);
  const Motors mixed = brakeTargetFor({-80, 80}, 50);
  assert(mixed.left == 40 && mixed.right == -40);
  const Motors asym = brakeTargetFor({40, -20}, 50);
  assert(asym.left == -20 && asym.right == 10);
  // Full strength reverses the whole speed.
  const Motors full = brakeTargetFor({100, -100}, 100);
  assert(full.left == -100 && full.right == 100);
  // 0 disables the reverse pulse; a stationary rover has nothing to brake.
  const Motors off = brakeTargetFor({60, 60}, 0);
  assert(off.left == 0 && off.right == 0);
  const Motors idle = brakeTargetFor({0, 0}, 60);
  assert(idle.left == 0 && idle.right == 0);
  // Out-of-range strength clamps to 100 %.
  const Motors clamped = brakeTargetFor({60, 60}, 250);
  assert(clamped.left == -60 && clamped.right == -60);
}

static void test_threshold_alarm() {
  bool latched = false;
  // First sample below the threshold: silent.
  assert(!crossedThreshold(20.0f, 50.0f, 2.0f, latched));
  // Rising past it: fires once.
  assert(crossedThreshold(55.0f, 50.0f, 2.0f, latched));
  // Still hot on the next samples: silent.
  assert(!crossedThreshold(60.0f, 50.0f, 2.0f, latched));
  assert(!crossedThreshold(51.0f, 50.0f, 2.0f, latched));
  // Inside the hysteresis band: still latched, no re-fire.
  assert(!crossedThreshold(49.5f, 50.0f, 2.0f, latched));
  // Dropped clear of the band: re-armed.
  assert(!crossedThreshold(47.0f, 50.0f, 2.0f, latched));
  assert(crossedThreshold(52.0f, 50.0f, 2.0f, latched));
}

static void test_alert_verdict() {
  // A status the server accepted, and the two ways it can refuse the same payload.
  assert(classifyAlert(200) == AlertVerdict::Ok);
  assert(classifyAlert(204) == AlertVerdict::Ok);
  assert(classifyAlert(401) == AlertVerdict::Denied);
  assert(classifyAlert(403) == AlertVerdict::Denied);
  assert(classifyAlert(400) == AlertVerdict::Rejected);
  assert(classifyAlert(500) == AlertVerdict::ServerError);
  assert(classifyAlert(503) == AlertVerdict::ServerError);
  // No status at all: the request never reached the server.
  assert(classifyAlert(0) == AlertVerdict::Transport);
  assert(classifyAlert(-1) == AlertVerdict::Transport);
  assert(strcmp(alertVerdictText(AlertVerdict::Denied), "ditolak") == 0);
}

int main() {
  test_mix_directions();
  test_mix_drive();
  test_speed_clamped();
  test_ramp_limits_step();
  test_brake_step();
  test_command_timeout();
  test_servo_mapping();
  test_brake_target();
  test_threshold_alarm();
  test_alert_verdict();
  printf("echo_core: all assertions passed\n");
  return 0;
}
