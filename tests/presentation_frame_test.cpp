#include <cassert>
#include <string>

#include "../firmware/main_device/presentation_frame.h"
#include "../firmware/main_device/runtime_io.h"

struct SerialSource {
  std::string pending;
  std::size_t readCount = 0;

  int read() {
    if (readCount == pending.size()) return -1;
    return pending[readCount++];
  }
};

std::string constantPayload(std::size_t bytes, bool allOn = false) {
  const char character = allOn ? '/' : 'A';
  std::string encoded((bytes / 3) * 4, character);
  if (bytes % 3 == 1) encoded += allOn ? "/w==" : "AA==";
  if (bytes % 3 == 2) encoded += allOn ? "//8=" : "AAA=";
  return encoded;
}

int main() {
  PresentationFrame receiver;
  const std::string full = constantPayload(OLED_FRAME_BYTES);
  const std::string twoPages = constantPayload(2 * OLED_WIDTH, true);
  assert(!receiver.accept(("1:81:" + twoPages).c_str()));
  assert(!receiver.accept(("0:FF:" + full).c_str()));
  assert(!receiver.accept(("4294967296:FF:" + full).c_str()));
  assert(!receiver.accept(("1:FF:" + full.substr(1)).c_str()));
  assert(receiver.accept(("1:FF:" + full).c_str()));
  assert(receiver.sequence() == 1);

  assert(!receiver.accept(("3:81:" + twoPages).c_str()));
  assert(!receiver.accept(("2:00:" + twoPages).c_str()));
  assert(!receiver.accept(("2:081:" + twoPages).c_str()));
  assert(!receiver.accept(("+2:81:" + twoPages).c_str()));
  std::string corrupt = twoPages;
  corrupt[100] = '*';
  assert(!receiver.accept(("2:81:" + corrupt).c_str()));
  assert(receiver.sequence() == 1);
  assert(receiver.frame().pixels[0] == 0);

  assert(receiver.accept(("2:81:" + twoPages).c_str()));
  assert(receiver.accept(("2:81:" + twoPages).c_str()));
  assert(!receiver.accept(("2:81:" + constantPayload(2 * OLED_WIDTH)).c_str()));
  assert(receiver.sequence() == 2);
  assert(receiver.frame().pixels[0] == 0xFF);
  assert(receiver.frame().pixels[128] == 0);
  assert(receiver.frame().pixels[895] == 0);
  assert(receiver.frame().pixels[896] == 0xFF);
  assert(receiver.frame().pixels[1023] == 0xFF);

  assert(receiver.accept(("1:ff:" + full).c_str()));
  assert(receiver.sequence() == 1);
  assert(receiver.frame().pixels[1023] == 0);

  SerialSource uart;
  uart.pending = "CMD:DISPLAY:4294967295:FF:" + full + "\r\n";
  SerialLineBuffer<PresentationFrame::CommandCapacity> input;
  unsigned completed = 0;
  auto onLine = [&](char* line) {
    line[std::strlen(line) - 1] = '\0';
    assert(receiver.accept(line + std::strlen("CMD:DISPLAY:")));
    ++completed;
    return false;
  };
  while (uart.readCount < uart.pending.size()) {
    const std::size_t remaining = uart.pending.size() - uart.readCount;
    input.drain(uart, onLine);
    if (remaining > 64) assert(completed == 0);
  }
  assert(completed == 1);
  assert(receiver.sequence() == UINT32_MAX);
  assert(!receiver.accept(("1:10:" + constantPayload(OLED_WIDTH, true)).c_str()));
  assert(receiver.accept(("1:FF:" + full).c_str()));
  assert(receiver.accept(("2:10:" + constantPayload(OLED_WIDTH, true)).c_str()));
  assert(receiver.frame().pixels[4 * OLED_WIDTH] == 0xFF);

  TwoWire wire;
  OledTransport panel(wire, 21, 22);
  OledFrame frame{};
  assert(panel.present(frame, 0) == OledPresent::Updated);
  wire.transactions.clear();
  frame.pixels[0] = 0xFF;
  frame.pixels[OLED_FRAME_BYTES - 1] = 0xFF;
  assert(panel.present(frame, 20, false, true) == OledPresent::Updated);
  assert((wire.transactions.front().bytes == std::vector<uint8_t>{0, 0xAE}));
  assert((wire.transactions.back().bytes == std::vector<uint8_t>{0, 0xAF}));
  assert(wire.panelOn);

  frame.pixels[0] = 0;
  wire.transfersUntilFailure = 3;
  assert(panel.present(frame, 40, false, true) == OledPresent::Failed);
  assert(!wire.panelOn);
  assert(panel.present(frame, 540) == OledPresent::Updated);
  assert(wire.panelOn);
}
