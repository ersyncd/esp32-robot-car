#include <cassert>
#include <cstdio>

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

static void test_ramp_limits_step() {
  assert(stepToward(0, 100, 15) == 15);
  assert(stepToward(15, 100, 15) == 30);
  assert(stepToward(95, 100, 15) == 100);
  assert(stepToward(-95, -100, 15) == -100);
  assert(stepToward(50, 50, 15) == 50);
}

static void test_command_timeout() {
  assert(!commandExpired(1000, 900, 1500));
  assert(commandExpired(2400, 900, 1500));
  // millis() wraps: a command from just before the wrap must still be honoured.
  assert(!commandExpired(100, 4294967000u, 1500));
}

int main() {
  test_mix_directions();
  test_speed_clamped();
  test_ramp_limits_step();
  test_command_timeout();
  printf("echo_core: all assertions passed\n");
  return 0;
}
