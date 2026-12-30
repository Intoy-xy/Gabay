#include <cassert>
#include <cmath>

#include "../firmware/main_device/oled_animation.h"

int main() {
  OledTween position;
  position.start(19.0f, 37.0f, 1000, 160000, OledEase::InOut);
  assert(position.valueAt(1000) == 19.0f);
  assert(position.valueAt(161000) == 37.0f);
  assert(position.valueAt(400000) == 37.0f);
  assert(position.valueAt(81000) == 28.0f);
  const float interrupted = position.valueAt(41000);
  assert(std::fabs(interrupted - 21.25f) < 0.001f);

  // Reversing a selection starts at the currently displayed position.
  position.start(interrupted, 19.0f, 41000, 160000, OledEase::InOut);
  assert(position.valueAt(41000) == interrupted);
  assert(position.valueAt(201000) == 19.0f);

  position.start(0.0f, 16.0f, 0, 100000, OledEase::In);
  assert(position.valueAt(50000) == 4.0f);
  position.start(0.0f, 16.0f, 0, 100000, OledEase::Out);
  assert(position.valueAt(50000) == 12.0f);
  position.start(0.0f, 16.0f, 0, 100000, OledEase::Linear);
  assert(position.valueAt(50000) == 8.0f);

  // Late work skips deadlines and rejoins the same timeline without a burst.
  int64_t deadline = 1000;
  assert(advanceOledFrameDeadline(deadline, 1200) == 0);
  assert(deadline == 34333);
  assert(advanceOledFrameDeadline(deadline, 102000) == 2);
  assert(deadline == 134332);
}
