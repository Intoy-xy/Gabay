#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>

class UwbDistance {
public:
  void observe(int distanceCm, uint32_t now) {
    expire(now);
    if (distanceCm <= 0) return;

    lastReadingAt_ = now;
    window_[next_] = distanceCm;
    next_ = (next_ + 1) % WindowSize;
    if (count_ < WindowSize) ++count_;
    if (count_ < WindowSize) return;

    int sorted[WindowSize];
    std::copy_n(window_, WindowSize, sorted);
    std::sort(sorted, sorted + WindowSize);
    filteredCm_ = sorted[WindowSize / 2];

    const bool inZone = inArrivalZone(filteredCm_);
    if (inZone == arrived_) transitionCount_ = 0;
    else ++transitionCount_;
    const bool zoneChanged = transitionCount_ == ConfirmSamples;
    if (zoneChanged) {
      arrived_ = inZone;
      transitionCount_ = 0;
    }

    // Keep the digits still for small changes while letting real movement through.
    if (displayCm_ < 0 || zoneChanged ||
        (inZone == arrived_ && now - displayUpdatedAt_ >= DisplayIntervalMs &&
         std::abs(filteredCm_ - displayCm_) >= DisplayChangeCm)) {
      displayCm_ = filteredCm_;
      displayUpdatedAt_ = now;
    }
  }

  void expire(uint32_t now) {
    if (count_ && now - lastReadingAt_ > StaleMs) reset();
  }

  void reset() {
    next_ = count_ = transitionCount_ = 0;
    filteredCm_ = displayCm_ = -1;
    arrived_ = false;
  }

  void setSimulated(int distanceCm) {
    reset();
    filteredCm_ = displayCm_ = distanceCm;
    arrived_ = inArrivalZone(distanceCm);
  }

  int filteredCm() const { return filteredCm_; }
  int displayCm() const { return displayCm_; }
  bool arrived() const { return arrived_; }

private:
  static constexpr uint8_t WindowSize = 5;
  static constexpr uint8_t ConfirmSamples = 3;
  static constexpr uint32_t StaleMs = 1500;
  static constexpr uint32_t DisplayIntervalMs = 400;
  static constexpr int DisplayChangeCm = 3;

  static bool inArrivalZone(int distanceCm) {
    return distanceCm >= 1 && distanceCm <= 10;
  }

  int window_[WindowSize];
  uint8_t next_ = 0, count_ = 0, transitionCount_ = 0;
  uint32_t lastReadingAt_ = 0, displayUpdatedAt_ = 0;
  int filteredCm_ = -1, displayCm_ = -1;
  bool arrived_ = false;
};
