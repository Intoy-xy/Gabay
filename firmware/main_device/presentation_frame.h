#pragma once

#include "oled_transport.h"

// Host packets contain whole 128-byte hardware pages in ascending page order.
// Decode and validate the entire packet before changing any visible pixels.
class PresentationFrame {
public:
  static constexpr std::size_t CommandCapacity =
      sizeof("CMD:DISPLAY:4294967295:FF:") + ((OLED_FRAME_BYTES + 2) / 3) * 4 + 1;

  bool accept(const char* text) {
    uint32_t next = 0;
    while (*text >= '0' && *text <= '9') {
      const unsigned digit = *text++ - '0';
      if (next > (UINT32_MAX - digit) / 10) return false;
      next = next * 10 + digit;
    }
    if (next == 0 || *text++ != ':' || !text[0] || !text[1] || text[2] != ':') return false;
    const int high = hexValue(text[0]);
    const int low = hexValue(text[1]);
    if (high < 0 || low < 0) return false;
    const unsigned mask = 16 * high + low;
    if (!mask || (mask != 0xFF && (!sequence_ || (next != sequence_ && next != sequence_ + 1)))) {
      return false;
    }

    std::size_t bytes = 0;
    for (unsigned page = 0; page < OLED_ROWS; ++page) {
      if (mask & (1U << page)) bytes += OLED_WIDTH;
    }
    if (!decode(text + 3, bytes)) return false;

    const bool retry = mask != 0xFF && next == sequence_;
    if (retry && mask != mask_) return false;
    std::size_t offset = 0;
    for (unsigned page = 0; page < OLED_ROWS; ++page) {
      if (!(mask & (1U << page))) continue;
      uint8_t* pixels = frame_.pixels + page * OLED_WIDTH;
      if (retry) {
        if (std::memcmp(pixels, decoded_ + offset, OLED_WIDTH) != 0) return false;
      } else {
        std::memcpy(pixels, decoded_ + offset, OLED_WIDTH);
      }
      offset += OLED_WIDTH;
    }
    sequence_ = next;
    mask_ = mask;
    return true;
  }

  uint32_t sequence() const { return sequence_; }
  bool full() const { return mask_ == 0xFF; }
  const OledFrame& frame() const { return frame_; }

private:
  static int hexValue(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    return -1;
  }

  static int base64Value(char value) {
    if (value >= 'A' && value <= 'Z') return value - 'A';
    if (value >= 'a' && value <= 'z') return value - 'a' + 26;
    if (value >= '0' && value <= '9') return value - '0' + 52;
    if (value == '+') return 62;
    if (value == '/') return 63;
    return -1;
  }

  bool decode(const char* encoded, std::size_t bytes) {
    if (std::strlen(encoded) != ((bytes + 2) / 3) * 4) return false;
    for (std::size_t written = 0; written < bytes;) {
      const int a = base64Value(encoded[0]);
      const int b = base64Value(encoded[1]);
      if (a < 0 || b < 0) return false;
      decoded_[written++] = a << 2 | b >> 4;
      if (written == bytes) return (b & 0x0F) == 0 && encoded[2] == '=' && encoded[3] == '=';

      const int c = base64Value(encoded[2]);
      if (c < 0) return false;
      decoded_[written++] = b << 4 | c >> 2;
      if (written == bytes) return (c & 3) == 0 && encoded[3] == '=';

      const int d = base64Value(encoded[3]);
      if (d < 0) return false;
      decoded_[written++] = c << 6 | d;
      encoded += 4;
    }
    return true;
  }

  OledFrame frame_{};
  uint8_t decoded_[OLED_FRAME_BYTES];
  uint32_t sequence_ = 0;
  unsigned mask_ = 0;
};
