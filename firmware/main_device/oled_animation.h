#pragma once

#include <cstdint>

constexpr int64_t OLED_FRAME_PERIOD_US = 33333;

inline uint32_t advanceOledFrameDeadline(int64_t& deadline, int64_t now) {
  const auto missed = static_cast<uint32_t>((now - deadline) / OLED_FRAME_PERIOD_US);
  deadline += (static_cast<int64_t>(missed) + 1) * OLED_FRAME_PERIOD_US;
  return missed;
}

enum class OledEase { Linear, In, Out, InOut };

class OledTween {
public:
  void start(float from, float to, int64_t now, int32_t duration, OledEase curve) {
    first = from;
    last = to;
    startedAt = now;
    durationUs = duration;
    easing = curve;
  }

  bool activeAt(int64_t now) const { return now - startedAt < durationUs; }

  float valueAt(int64_t now) const {
    if (!activeAt(now)) return last;
    if (now <= startedAt) return first;
    float t = static_cast<float>(now - startedAt) / durationUs;
    switch (easing) {
      case OledEase::Linear: break;
      case OledEase::In: t *= t; break;
      case OledEase::Out: t *= 2.0f - t; break;
      case OledEase::InOut:
        t = t < 0.5f ? 2.0f * t * t : 1.0f - 2.0f * (1.0f - t) * (1.0f - t);
        break;
    }
    return first + (last - first) * t;
  }

private:
  float first = 0;
  float last = 0;
  int64_t startedAt = 0;
  int32_t durationUs = 0;
  OledEase easing = OledEase::Linear;
};
