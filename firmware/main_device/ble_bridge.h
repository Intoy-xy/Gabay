#pragma once

namespace gabay_ble {
bool begin();
void receiveFromLaptop(const char* text);
void forwardToLaptop();
}  // namespace gabay_ble
