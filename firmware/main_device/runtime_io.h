#pragma once

#include <cstddef>
#include <cstdint>

// Retain partial lines between loop iterations without waiting for another byte.
template <std::size_t Capacity>
class SerialLineBuffer {
  static_assert(Capacity >= 2, "A serial line needs room for data and a terminator");

public:
  // HandleLine returns false to pause after a complete line.
  template <typename Source, typename HandleLine>
  void drain(Source& source, HandleLine handleLine, std::size_t byteBudget = 64) {
    for (std::size_t i = 0; i < byteBudget; ++i) {
      const int byte = source.read();
      if (byte < 0) return;
      if (byte == '\n') {
        bool keepReading = true;
        if (!discarding_ && size_ > 0) {
          bytes_[size_] = '\0';
          keepReading = handleLine(bytes_);
        }
        reset();
        if (!keepReading) return;
      } else if (!discarding_) {
        if (byte == 0 || size_ == Capacity - 1) discarding_ = true;
        else bytes_[size_++] = static_cast<char>(byte);
      }
    }
  }

  void reset() {
    size_ = 0;
    discarding_ = false;
  }

private:
  char bytes_[Capacity];
  std::size_t size_ = 0;
  bool discarding_ = false;
};

class BuzzerFeedback {
public:
  bool enqueue(std::uint8_t pulses, std::uint16_t onMs, std::uint16_t offMs,
               bool acknowledge = false) {
    if (pulses == 0 || pendingCount_ == QueueCapacity) return false;
    const std::uint8_t tail = (head_ + pendingCount_) % QueueCapacity;
    pending_[tail] = {onMs, offMs, pulses, acknowledge};
    ++pendingCount_;
    return true;
  }

  // Returns true while feedback owns the buzzer, including the final off edge.
  template <typename SetLevel, typename Acknowledge>
  bool update(std::uint32_t now, SetLevel setLevel, Acknowledge acknowledge) {
    if (active_.pulses == 0) {
      if (pendingCount_ == 0) return false;
      active_ = pending_[head_];
      head_ = (head_ + 1) % QueueCapacity;
      --pendingCount_;
      high_ = true;
    } else {
      if (now - changedAt_ < (high_ ? active_.onMs : active_.offMs)) return true;
      high_ = !high_;
      if (!high_) --active_.pulses;
    }

    changedAt_ = now;
    setLevel(high_);
    if (active_.pulses == 0 && active_.acknowledge) acknowledge();
    return true;
  }

private:
  static constexpr std::uint8_t QueueCapacity = 8;
  struct Cue {
    std::uint16_t onMs;
    std::uint16_t offMs;
    std::uint8_t pulses;
    bool acknowledge;
  };

  Cue pending_[QueueCapacity];
  Cue active_ = {};
  std::uint32_t changedAt_ = 0;
  std::uint8_t head_ = 0;
  std::uint8_t pendingCount_ = 0;
  bool high_ = false;
};
