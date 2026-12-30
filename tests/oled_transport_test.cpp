#include <cassert>

#include "../firmware/main_device/oled_transport.h"

std::size_t dataBytes(const TwoWire& wire) {
  std::size_t count = 0;
  for (const auto& transaction : wire.transactions) {
    if (!transaction.bytes.empty() && transaction.bytes[0] == 0x40) {
      count += transaction.bytes.size() - 1;
    }
  }
  return count;
}

void aViewChangePatchesItsChangedBytesWithoutBlanking() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  assert(panel.present(frame, 0) == OledPresent::Updated);
  assert(dataBytes(wire) == 1024);
  wire.transactions.clear();

  frame.pixels[3] = 0x81;
  frame.pixels[7 * 128 + 119] = 0x42;
  assert(panel.present(frame, 20) == OledPresent::Updated);
  assert(dataBytes(wire) == 2);
  assert(panel.lastDataBytes() == 2);
  assert(wire.transactions.size() == 4);
#if LAKBAY_OLED_SH1106
  assert((wire.transactions[0].bytes == std::vector<uint8_t>{0x00, 0xB0, 0x05, 0x10}));
  assert((wire.transactions[2].bytes == std::vector<uint8_t>{0x00, 0xB7, 0x09, 0x17}));
#else
  assert((wire.transactions[0].bytes == std::vector<uint8_t>{0x00, 0x21, 3, 3, 0x22, 0, 0}));
  assert((wire.transactions[2].bytes == std::vector<uint8_t>{0x00, 0x21, 119, 119, 0x22, 7, 7}));
#endif
  assert((wire.transactions[1].bytes == std::vector<uint8_t>{0x40, 0x81}));
  assert((wire.transactions[3].bytes == std::vector<uint8_t>{0x40, 0x42}));
  for (const auto& transaction : wire.transactions) {
    assert(transaction.bytes != std::vector<uint8_t>({0x00, 0xAE}));
  }

  wire.transactions.clear();
  assert(panel.present(frame, 2000) == OledPresent::Idle);
  assert(wire.transactions.empty());
  assert(panel.lastDataBytes() == 0);
}

void separateHorizontalRunsDoNotTransmitTheGap() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  panel.present(frame, 0);
  wire.transactions.clear();

  frame.pixels[2 * 128 + 3] = 0x11;
  frame.pixels[2 * 128 + 5] = 0x22;
  frame.pixels[2 * 128 + 100] = 0x33;
  panel.present(frame, 20);
  assert(wire.transactions.size() == 4);
  assert((wire.transactions[1].bytes == std::vector<uint8_t>{0x40, 0x11, 0, 0x22}));
  assert((wire.transactions[3].bytes == std::vector<uint8_t>{0x40, 0x33}));
}

void horizontalModePacksEqualSpansAcrossPageBoundaries() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  panel.present(frame, 0);
  wire.transactions.clear();

  for (int row = 0; row < 3; ++row) {
    for (int x = 0; x < 50; ++x) {
      frame.pixels[row * 128 + 17 + x] = static_cast<uint8_t>(row * 50 + x + 1);
    }
  }
  panel.present(frame, 20);
  assert(dataBytes(wire) == 150);
#if LAKBAY_OLED_SH1106
  assert(wire.transactions.size() == 6);
#else
  assert(wire.transactions.size() == 3);
  assert((wire.transactions[0].bytes == std::vector<uint8_t>{0x00, 0x21, 17, 66, 0x22, 0, 2}));
  assert(wire.transactions[1].bytes.size() == 128);
  assert(wire.transactions[1].bytes[51] == 51);
  assert(wire.transactions[1].bytes[127] == 127);
  assert(wire.transactions[2].bytes.size() == 24);
  assert(wire.transactions[2].bytes[1] == 128);
  assert(wire.transactions[2].bytes[23] == 150);
#endif
}

void staticViewsOnlyProbeForPresenceAndRecoverAfterRemoval() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  assert(panel.maintenanceInMs(0) == 0);
  panel.present(frame, 0);
  wire.transactions.clear();
  assert(panel.maintenanceInMs(2499) == 1);
  assert(panel.present(frame, 2500) == OledPresent::Idle);
  assert(wire.transactions.size() == 1 && wire.transactions[0].bytes.empty());

  wire.attachedAddress = 0;
  assert(panel.present(frame, 5000) == OledPresent::Failed);
  assert(panel.address() == 0 && panel.maintenanceInMs(5001) == 499);
  wire.transactions.clear();
  assert(panel.present(frame, 5100) == OledPresent::Idle);
  assert(wire.transactions.empty());
  assert(panel.present(frame, 5500) == OledPresent::Failed);
  assert(panel.clock() == 400000);

  wire.transactions.clear();
  wire.attachedAddress = 0x3D;
  assert(panel.present(frame, 6000) == OledPresent::Updated);
  assert(panel.address() == 0x3D && panel.clock() == 400000);
  assert(dataBytes(wire) == 1024);

  wire.transactions.clear();
  panel.requestResync();
  assert(panel.maintenanceInMs(6001) == 0);
  assert(panel.present(frame, 6001) == OledPresent::Updated);
  assert(panel.lastDataBytes() == 1024);
  assert(wire.transactions.front().bytes[1] != 0xAE);

  wire.transactions.clear();
  frame.pixels[0] = 0x55;
  panel.requestResync();
  assert(panel.present(frame, 6002, false, true) == OledPresent::Updated);
  assert(panel.lastDataBytes() == OLED_FRAME_BYTES);
  assert(wire.transactions.front().bytes[1] == 0xAE);
  assert((wire.transactions.back().bytes == std::vector<uint8_t>{0x00, 0xAF}));
}

void anInterruptedTransferInvalidatesDisplayRamAndRetriesAtStandardSpeed() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  const uint32_t start = UINT32_MAX - 20;
  panel.present(frame, start);
  wire.transactions.clear();

  frame.pixels[0] = 0x12;
  frame.pixels[127] = 0x34;
  wire.transfersUntilFailure = 4;
  assert(panel.present(frame, start + 10) == OledPresent::Failed);
  assert(panel.address() == 0 && panel.failures() == 1);
  assert(panel.lastDataBytes() == 1);
  assert(panel.maintenanceInMs(start + 20) == 490);
  assert(panel.present(frame, start + 510) == OledPresent::Updated);
  assert(panel.address() == 0x3C && panel.clock() == 100000);
  assert(panel.lastDataBytes() == 1024);
}

void aPanelThatCannotAckAtFastSpeedCanStartAtStandardSpeed() {
  TwoWire wire;
  wire.maxClock = 100000;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  assert(panel.present(frame, 0) == OledPresent::Updated);
  assert(panel.address() == 0x3C && panel.clock() == 100000);
  assert(panel.failures() == 0);
}

void aResetPanelThatStillAcksIsRepaintedWithoutBlankingHealthyPanels() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  panel.present(frame, 0);
  assert(wire.panelOn);
  wire.panelOn = false; // Simulate an independent panel reset while I2C still ACKs.
  frame.pixels[3] = 0x89;
  panel.present(frame, 2999);
  assert(!wire.panelOn);
  wire.transactions.clear();
  assert(panel.present(frame, 3000, true) == OledPresent::Idle);
  assert(!wire.panelOn && wire.transactions.empty());
  assert(panel.present(frame, 3100) == OledPresent::Refreshed);
  assert(dataBytes(wire) == OLED_WIDTH);
  assert(wire.transactions.front().bytes[1] != 0xAE);
  // A new UI update during the maintenance sequence gets the next opportunity.
  wire.transactions.clear();
  frame.pixels[3] = 0x67;
  assert(panel.present(frame, 3101, true) == OledPresent::Updated);
  assert((wire.transactions[1].bytes == std::vector<uint8_t>{0x40, 0x67}));
  assert(dataBytes(wire) == 1 + OLED_WIDTH);
  for (unsigned row = 2; row < OLED_ROWS; ++row) {
    assert(panel.maintenanceInMs(3100 + row) == 0);
    wire.transactions.clear();
    assert(panel.present(frame, 3100 + row) == OledPresent::Refreshed);
    assert(dataBytes(wire) == OLED_WIDTH);
  }
  assert(wire.panelOn && panel.refreshes() == 1);
  assert((wire.transactions.back().bytes == std::vector<uint8_t>{0x00, 0xAF}));
}

void anUnfinishedWireRestartCannotStartAnUnbufferedBus() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  panel.present(frame, 0);
  wire.transfersUntilFailure = 1;
  wire.stopsUntilSuccess = 2;
  frame.pixels[3] = 0x89;
  assert(panel.present(frame, 10) == OledPresent::Failed);
  assert(panel.present(frame, 510) == OledPresent::Failed);
  assert(wire.starts == 1);
  assert(panel.present(frame, 1010) == OledPresent::Updated);
  assert(wire.starts == 2);
  assert(wire.panelOn);
}

void aPayloadNackFallsBackWithoutRestartingAnOtherwiseHealthyBus() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  panel.present(frame, 0);
  wire.transfersUntilFailure = 2;
  wire.simulatedError = 2;
  frame.pixels[3] = 0x89;
  assert(panel.present(frame, 10) == OledPresent::Failed);
  assert(panel.lastWireError() == 2);
  assert(panel.present(frame, 510) == OledPresent::Updated);
  assert(panel.clock() == 100000 && wire.starts == 1);
}

void anErrorDuringMaintenanceRequiresACompleteReconnect() {
  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame = {};
  assert(panel.failedBusLines() == 0xFF);
  panel.present(frame, 0);
  assert(panel.present(frame, 3000) == OledPresent::Refreshed);
  wire.transfersUntilFailure = 1;
  fakeBusLines() = 2;  // SDA low, SCL high at the failed transfer
  assert(panel.present(frame, 3001) == OledPresent::Failed);
  assert(panel.lastWireError() == 5 && panel.failedBusLines() == 2);
  assert(panel.lastDataBytes() == 0 && panel.address() == 0);
  assert(panel.refreshes() == 0);
  fakeBusLines() = 3;
  frame.pixels[1] = 0x11;
  assert(panel.present(frame, 3501) == OledPresent::Updated);
  assert(panel.lastDataBytes() == OLED_FRAME_BYTES && panel.failedBusLines() == 2);
  assert(panel.maintenanceInMs(3501) == 2500);
}

int main() {
  anErrorDuringMaintenanceRequiresACompleteReconnect();
  aResetPanelThatStillAcksIsRepaintedWithoutBlankingHealthyPanels();
  anUnfinishedWireRestartCannotStartAnUnbufferedBus();
  aPayloadNackFallsBackWithoutRestartingAnOtherwiseHealthyBus();
  aViewChangePatchesItsChangedBytesWithoutBlanking();
  separateHorizontalRunsDoNotTransmitTheGap();
  horizontalModePacksEqualSpansAcrossPageBoundaries();
  staticViewsOnlyProbeForPresenceAndRecoverAfterRemoval();
  anInterruptedTransferInvalidatesDisplayRamAndRetriesAtStandardSpeed();
  aPanelThatCannotAckAtFastSpeedCanStartAtStandardSpeed();
}
