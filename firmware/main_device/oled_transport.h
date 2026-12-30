#pragma once

#include <Wire.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

#ifndef LAKBAY_OLED_SH1106
#define LAKBAY_OLED_SH1106 0
#endif

constexpr uint8_t OLED_WIDTH = 128;
constexpr uint8_t OLED_HEIGHT = 64;
constexpr uint8_t OLED_ROWS = OLED_HEIGHT / 8;
constexpr size_t OLED_FRAME_BYTES = OLED_WIDTH * OLED_ROWS;

struct OledFrame {
  uint8_t pixels[OLED_FRAME_BYTES];
};

enum class OledPresent { Idle, Updated, Refreshed, Failed };

// Only the OLED task uses Wire and this shadow of the last ACKed frame.
class OledTransport {
public:
  OledTransport(TwoWire& bus, int sda, int scl) : bus(bus), sda(sda), scl(scl) {}

  uint8_t address() const { return panelAddress; }
  uint32_t clock() const { return busClock; }
  uint32_t failures() const { return writeFailures; }
  uint32_t refreshes() const { return maintenanceRefreshes; }
  uint8_t lastWireError() const { return wireError; }
  uint8_t failedBusLines() const { return failedLines; }
  uint16_t lastDataBytes() const { return dataBytes; }

  uint32_t maintenanceInMs(uint32_t now, bool animated = false) const {
    if (needsResync) return 0;
    const uint32_t interval = panelAddress ? PRESENCE_MS : RETRY_MS;
    const uint32_t untilContact = remaining(now, lastContact, interval);
    if (!panelAddress) return untilContact;
    const uint32_t untilRefresh = refreshInMs(now, animated);
    return untilContact < untilRefresh ? untilContact : untilRefresh;
  }

  void requestResync() { needsResync = true; }

  OledPresent present(const OledFrame& frame, uint32_t now, bool animated = false,
                      bool blankUpdate = false) {
    dataBytes = 0;
    failureStatus = 0;
    attemptLines = 0xFF;
    const bool reconnecting = panelAddress == 0;
    if (reconnecting && maintenanceInMs(now, animated) != 0) return OledPresent::Idle;
    const bool changed = !reconnecting && std::memcmp(shown, frame.pixels, OLED_FRAME_BYTES) != 0;

    if (reconnecting || needsResync) {
      needsResync = false;
      bool busFault = false;
      if (reconnecting && !connect(busFault)) return fail(now, busFault);
      if (!configure(reconnecting || blankUpdate) || !writeFullFrame(frame) || !command(0xAF)) {
        return failWrite(now);
      }
      refreshPage = 0;
      lastRefresh = now;
    } else if (changed && blankUpdate) {
      // Leave the panel dark if a menu-sized transfer fails partway through.
      if (!command(0xAE) || !writeFullFrame(frame) || !command(0xAF)) return failWrite(now);
      refreshPage = 0;
      lastRefresh = now;
    } else {
      if (changed && !writeChanges(frame)) return failWrite(now);
      if (refreshInMs(now, animated) == 0) {
        if (!refreshOnePage(frame, now)) return failWrite(now);
        lastContact = now;
        if (!changed) return OledPresent::Refreshed;
      } else if (!changed) {
        if (remaining(now, lastContact, PRESENCE_MS) == 0) {
          const uint8_t status = probe(panelAddress);
          if (status != 0) return fail(now, status != 2);
          lastContact = now;
        }
        return OledPresent::Idle;
      }
    }

    std::memcpy(shown, frame.pixels, OLED_FRAME_BYTES);
    lastContact = now;
    return OledPresent::Updated;
  }

private:
  static constexpr bool SH1106 = LAKBAY_OLED_SH1106 != 0;
  static constexpr uint32_t FAST_HZ = 400000;
  static constexpr uint32_t STANDARD_HZ = 100000;
  static constexpr uint32_t RETRY_MS = 500;
  static constexpr uint32_t PRESENCE_MS = 2500;
  static constexpr uint32_t REFRESH_MS = 3000;
  static constexpr uint32_t ANIMATION_GRACE_MS = 350;
  // The ESP32 Arduino Wire TX buffer has 128 bytes including this control byte.
  static constexpr size_t DATA_CHUNK = 127;
  // Each write has address/control bytes and a fixed software/start-stop cost.
  // Budget two extra byte times per transaction when comparing dirty regions.
  static constexpr uint8_t TRANSACTION_COST = 4;
  static constexpr uint8_t WINDOW_OVERHEAD = (SH1106 ? 3 : 6) + TRANSACTION_COST;
  static constexpr uint8_t MERGE_GAP = WINDOW_OVERHEAD + TRANSACTION_COST;
  static constexpr size_t MAX_REGIONS = OLED_ROWS * (1 + (OLED_WIDTH - 1) / (MERGE_GAP + 2));

  struct Region {
    uint8_t left, right, top, bottom;

    size_t width() const { return right - left + 1; }
    size_t rows() const { return bottom - top + 1; }
  };

  TwoWire& bus;
  const int sda;
  const int scl;
  bool busStarted = false;
  bool stopPending = false;
  bool needsResync = true;
  uint8_t panelAddress = 0;
  uint32_t busClock = FAST_HZ;
  uint32_t writeFailures = 0;
  uint32_t maintenanceRefreshes = 0;
  uint32_t lastContact = 0;
  uint32_t lastRefresh = 0;
  uint8_t refreshPage = 0;
  uint16_t dataBytes = 0;
  uint8_t failureStatus = 0;
  uint8_t wireError = 0;
  uint8_t failedLines = 0xFF;
  uint8_t attemptLines = 0xFF;
  uint8_t shown[OLED_FRAME_BYTES] = {};

  static uint32_t remaining(uint32_t now, uint32_t since, uint32_t interval) {
    const uint32_t elapsed = now - since;
    return elapsed < interval ? interval - elapsed : 0;
  }

  uint32_t refreshInMs(uint32_t now, bool animated) const {
    // I²C cannot report a controller reset that leaves the address responding.
    // Keep refresh independent of normal dirty writes and wait briefly for motion.
    if (refreshPage != 0) return 0;
    return remaining(now, lastRefresh, REFRESH_MS + (animated ? ANIMATION_GRACE_MS : 0));
  }

  // Check the scene queue between repair pages. A 128-byte page costs about
  // 12 ms at 100 kHz; a full periodic repair in one call costs nearly 100 ms.
  bool refreshOnePage(const OledFrame& frame, uint32_t now) {
    if (refreshPage == 0 && !configure(false)) return false;
    if (!writeRegion(frame, {0, OLED_WIDTH - 1, refreshPage, refreshPage})) return false;
    if (++refreshPage == OLED_ROWS) {
      if (!command(0xAF)) return false;
      refreshPage = 0;
      lastRefresh = now;
      ++maintenanceRefreshes;
    }
    return true;
  }

  void sampleFailure(uint8_t status) {
    failureStatus = status;
    attemptLines = (digitalRead(sda) ? 1U : 0U) | (digitalRead(scl) ? 2U : 0U);
  }

  uint8_t probe(uint8_t address) {
    bus.beginTransmission(address);
    const uint8_t status = bus.endTransmission();
    if (status != 0 && (failureStatus == 0 || status != 2)) sampleFailure(status);
    return status;
  }

  bool findPanel(bool& busFault) {
    for (uint8_t address = 0x3C; address <= 0x3D; ++address) {
      const uint8_t status = probe(address);
      if (status == 0) {
        panelAddress = address;
        return true;
      }
      if (status != 2) busFault = true;
    }
    return false;
  }

  bool setClock(uint32_t frequency) {
    if (bus.setClock(frequency)) {
      busClock = frequency;
      return true;
    }
    failureStatus = 4;
    attemptLines = 0xFF;
    stopBus();
    return false;
  }

  bool stopBus() {
    // Wire frees its buffers even if the IDF driver could not be removed.
    // Complete a failed teardown before calling begin() or touching the bus.
    stopPending = !bus.end();
    busStarted = false;
    return !stopPending;
  }

  bool connect(bool& busFault) {
    if (stopPending && !stopBus()) {
      failureStatus = 4;
      busFault = true;
      return false;
    }
    if (!busStarted) {
      bus.setTimeOut(20);
      busStarted = bus.begin(sda, scl, busClock);
      if (!busStarted) {
        failureStatus = 4;
        busFault = true;
        return false;
      }
    }
    if (findPanel(busFault)) return true;
    if (busClock == FAST_HZ) {
      if (!setClock(STANDARD_HZ)) {
        busFault = true;
        return false;
      }
      if (findPanel(busFault)) return true;
    }
    // A missing device is not evidence that the next one needs a slower bus.
    if (!busFault && busStarted && busClock != FAST_HZ && !setClock(FAST_HZ)) busFault = true;
    return false;
  }

  OledPresent failWrite(uint32_t now) {
    if (failureStatus != 2) return fail(now, true);
    // Wire reports address and payload NACKs alike. A panel that still ACKs
    // the address may need the standard clock for longer packets.
    if (busClock == FAST_HZ && probe(panelAddress) == 0 && !setClock(STANDARD_HZ)) {
      return fail(now, true);
    }
    return fail(now, failureStatus != 2);
  }

  OledPresent fail(uint32_t now, bool resetBus) {
    if (resetBus) {
      if (busStarted) stopBus();
      busClock = STANDARD_HZ;
    }
    panelAddress = 0;
    refreshPage = 0;
    lastContact = now;
    ++writeFailures;
    wireError = failureStatus;
    failedLines = attemptLines;
    return OledPresent::Failed;
  }

  bool write(uint8_t control, const uint8_t* bytes, size_t count) {
    bus.beginTransmission(panelAddress);
    const size_t header = bus.write(control);
    const size_t payload = bus.write(bytes, count);
    const uint8_t status = bus.endTransmission();
    const uint8_t error = status != 0 ? status : header != 1 || payload != count ? 1 : 0;
    if (error != 0) sampleFailure(error);
    return error == 0;
  }

  bool command(uint8_t byte) { return write(0x00, &byte, 1); }

  bool configure(bool blank) {
    // Keep a connected panel lit while restoring settings and its displayed image.
#if LAKBAY_OLED_SH1106
    static constexpr uint8_t settings[] = {
      0xAE,                         // Display off
      0xD5, 0x80,                   // Clock division
      0xA8, OLED_HEIGHT - 1,        // Multiplex ratio
      0xD3, 0x00, 0x40,             // Display offset and start line
      0xA1, 0xC8, 0xDA, 0x12,       // Segment/COM mapping
      0x81, 0x50, 0xD9, 0x22,       // Contrast and precharge
      0xA4, 0xA6,                   // Normal display from RAM
      0xAD, 0x8B, 0xDB, 0x35,       // DC-DC converter and VCOM deselect
    };
#else
    static constexpr uint8_t settings[] = {
      0xAE,                         // Display off
      0xD5, 0x80,                   // Clock division
      0xA8, OLED_HEIGHT - 1,        // Multiplex ratio
      0xD3, 0x00, 0x40,             // Display offset and start line
      0x8D, 0x14,                   // Enable the SSD1306 charge pump
      0x20, 0x00,                   // Horizontal memory addressing
      0xA1, 0xC8, 0xDA, 0x12,       // Segment/COM mapping
      0x81, 0xCF, 0xD9, 0xF1,       // Contrast and precharge
      0xDB, 0x40,                   // VCOM deselect
      0xA4, 0xA6, 0x2E,             // Normal display from RAM, without scrolling
    };
#endif
    const size_t start = blank ? 0 : 1;
    return write(0x00, settings + start, sizeof(settings) - start);
  }

  bool writeData(const uint8_t* pixels, size_t count) {
    while (count != 0) {
      const size_t chunk = count < DATA_CHUNK ? count : DATA_CHUNK;
      if (!write(0x40, pixels, chunk)) return false;
      dataBytes += chunk;
      pixels += chunk;
      count -= chunk;
    }
    return true;
  }

  bool writeRegion(const OledFrame& frame, const Region& region) {
    const size_t width = region.width();
    const uint8_t* start = frame.pixels + region.top * OLED_WIDTH + region.left;
#if LAKBAY_OLED_SH1106
    // The 128 visible columns start at column 2 of the SH1106's 132-column RAM.
    const uint8_t column = region.left + 2;
    const uint8_t page[] = {static_cast<uint8_t>(0xB0 | region.top),
                            static_cast<uint8_t>(column & 0x0F),
                            static_cast<uint8_t>(0x10 | (column >> 4))};
    return write(0x00, page, sizeof(page)) && writeData(start, width);
#else
    const uint8_t window[] = {0x21, region.left, region.right,
                              0x22, region.top, region.bottom};
    if (!write(0x00, window, sizeof(window))) return false;
    if (width == OLED_WIDTH || region.top == region.bottom) {
      return writeData(start, width * region.rows());
    }

    // Pack narrow, vertically adjacent runs into contiguous horizontal-mode data.
    uint8_t chunk[DATA_CHUNK];
    size_t used = 0;
    for (uint8_t row = region.top; row <= region.bottom; ++row) {
      const uint8_t* pixels = frame.pixels + row * OLED_WIDTH + region.left;
      size_t remaining = width;
      while (remaining != 0) {
        const size_t space = sizeof(chunk) - used;
        const size_t n = remaining < space ? remaining : space;
        std::memcpy(chunk + used, pixels, n);
        used += n;
        pixels += n;
        remaining -= n;
        if (used == sizeof(chunk)) {
          if (!writeData(chunk, used)) return false;
          used = 0;
        }
      }
    }
    return used == 0 || writeData(chunk, used);
#endif
  }

  bool writeFullFrame(const OledFrame& frame) {
    if (!SH1106) return writeRegion(frame, {0, OLED_WIDTH - 1, 0, OLED_ROWS - 1});
    for (uint8_t row = 0; row < OLED_ROWS; ++row) {
      if (!writeRegion(frame, {0, OLED_WIDTH - 1, row, row})) return false;
    }
    return true;
  }

  static size_t transferCost(size_t payload) {
    return WINDOW_OVERHEAD + payload +
           TRANSACTION_COST * ((payload + DATA_CHUNK - 1) / DATA_CHUNK);
  }

  bool writeChanges(const OledFrame& frame) {
    Region regions[MAX_REGIONS];
    size_t count = 0;
    for (uint8_t row = 0; row < OLED_ROWS; ++row) {
      const uint8_t* next = frame.pixels + row * OLED_WIDTH;
      const uint8_t* previous = shown + row * OLED_WIDTH;
      if (std::memcmp(next, previous, OLED_WIDTH) == 0) continue;

      uint8_t x = 0;
      while (x < OLED_WIDTH) {
        if (next[x] == previous[x]) {
          ++x;
          continue;
        }
        const uint8_t left = x;
        uint8_t right = x++;
        for (; x < OLED_WIDTH && x - right <= MERGE_GAP + 1; ++x) {
          if (next[x] != previous[x]) right = x;
        }

        // In SSD1306 horizontal mode a matching span can extend over more pages.
        if (!SH1106 && row != 0) {
          bool extended = false;
          for (size_t i = 0; i < count; ++i) {
            Region& region = regions[i];
            if (region.bottom + 1 == row && region.left == left && region.right == right) {
              region.bottom = row;
              extended = true;
              break;
            }
          }
          if (extended) continue;
        }
        regions[count++] = {left, right, row, row};
      }
    }

    size_t cost = 0;
    for (size_t i = 0; i < count; ++i) {
      cost += transferCost(regions[i].width() * regions[i].rows());
    }
    const size_t fullCost = SH1106 ? OLED_ROWS * transferCost(OLED_WIDTH)
                                   : transferCost(OLED_FRAME_BYTES);
    if (cost >= fullCost) return writeFullFrame(frame);
    for (size_t i = 0; i < count; ++i) {
      if (!writeRegion(frame, regions[i])) return false;
    }
    return true;
  }
};
