#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

inline uint8_t& fakeBusLines() {
  static uint8_t levels = 3;
  return levels;
}
inline int digitalRead(int pin) {
  return fakeBusLines() & (pin == 21 ? 1 : 2);
}

class TwoWire {
public:
  struct Transaction {
    uint8_t address;
    std::vector<uint8_t> bytes;
  };

  uint8_t attachedAddress = 0x3C;
  uint32_t maxClock = 400000;
  uint32_t clock = 0;
  unsigned transfersUntilFailure = 0;
  uint8_t simulatedError = 5;
  unsigned stopsUntilSuccess = 0;
  unsigned starts = 0;
  bool panelOn = false;
  std::vector<Transaction> transactions;

  bool begin(int, int, uint32_t frequency) {
    ++starts;
    return setClock(frequency);
  }
  bool end() {
    if (stopsUntilSuccess == 0) return true;
    --stopsUntilSuccess;
    return false;
  }
  void setTimeOut(uint16_t) {}
  bool setClock(uint32_t frequency) {
    clock = frequency;
    return true;
  }

  void beginTransmission(uint8_t address) { pending = {address, {}}; }
  std::size_t write(uint8_t byte) {
    if (pending.bytes.size() == 128) return 0;
    pending.bytes.push_back(byte);
    return 1;
  }
  std::size_t write(const uint8_t* bytes, std::size_t size) {
    std::size_t written = 0;
    while (written < size && write(bytes[written])) ++written;
    return written;
  }
  uint8_t endTransmission() {
    transactions.push_back(pending);
    if (transfersUntilFailure && --transfersUntilFailure == 0) return simulatedError;
    if (pending.address != attachedAddress || clock > maxClock) return 2;
    if (pending.bytes.size() > 1 && pending.bytes[0] == 0) {
      if (pending.bytes[1] == 0xAE) panelOn = false;
      if (pending.bytes[1] == 0xAF) panelOn = true;
    }
    return 0;
  }

private:
  Transaction pending;
};
