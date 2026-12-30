#include <cassert>
#include <cstring>
#include <string>
#include <vector>
#include "../firmware/main_device/ble_protocol.h"
#include "../firmware/main_device/runtime_io.h"

using namespace gabay_ble;

int main() {
  Bridge bridge;
  const uint16_t a = bridge.connect(0);
  const uint16_t b = bridge.connect(4);
  const uint16_t c = bridge.connect(6);
  assert(a && b && c && a != b && b != c && a != c);
  assert(bridge.connect(14) == 0);

  std::vector<std::string> requests;
  auto write = [&](uint16_t handle, const std::string& chunk) {
    bridge.write(handle, reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size(),
                 [&](uint16_t link, const char* data) {
      requests.push_back(std::to_string(link) + ":" + data);
    });
  };
  write(0, "{\"i\":");
  write(4, "{\"i\":2}\n");
  assert(requests.empty());  // Subscribe before requesting a response.
  bridge.subscribe(0, true);
  bridge.subscribe(4, true);
  write(0, "{\"i\":");
  write(4, "{\"i\":2}\n");
  write(0, "1}\r\n{\"i\":3}\n");
  assert((requests == std::vector<std::string>{
      std::to_string(b) + ":{\"i\":2}", std::to_string(a) + ":{\"i\":1}",
      std::to_string(a) + ":{\"i\":3}"}));

  write(0, "{\"x\":\"" + std::string(1016, 'a') + "\"}\n");
  assert(requests.size() == 4);
  write(0, "CMD:RESET\n{}\rCMD:RESET\n");
  write(0, std::string(1025, 'x') + "{}\n{}\n");
  assert(requests.size() == 5 && requests.back() == std::to_string(a) + ":{}");

  Frame line;
  assert(!line.parse("BLE::bad"));
  assert(!line.parse("BLE:-1:bad"));
  assert(!line.parse("BLE:65536:bad"));
  assert(!line.parse("BLE:3:"));
  assert(!line.parse("BLE:2:{}\nCMD:RESET"));
  assert(!line.parse(("BLE:9:" + std::string(651, 'x')).c_str()));
  assert(line.parse(("BLE:65535:" + std::string(650, 'x')).c_str()));
  assert(line.size == 651 && line.link == 65535);

  // Exercise the actual UART line reader with a full-length CRLF packet, a
  // discarded oversize packet, and the following valid command.
  struct Source {
    std::string bytes;
    std::size_t index = 0;
    int read() { return index < bytes.size() ? bytes[index++] : -1; }
  } serial;
  serial.bytes = "BLE:65535:" + std::string(MaxReply, 'x') + "\r\n";
  serial.bytes += "BLE:65535:" + std::string(MaxReply + 1, 'x') + "\r\nCMD:LINK\n";
  SerialLineBuffer<MaxSerialLine> input;
  std::vector<std::string> lines;
  while (serial.index < serial.bytes.size()) {
    input.drain(serial, [&](const char* text) {
      lines.emplace_back(text);
      return false;
    });
  }
  assert(lines.size() == 2 && line.parse(lines[0].c_str()));
  assert(line.size == 651 && line.link == 65535 && lines[1] == "CMD:LINK");

  const std::string unicast = "{\"body\":\"" + std::string(102, 'p') + "\"}";
  assert(line.parse(("BLE:" + std::to_string(a) + ":" + unicast).c_str()));
  bridge.enqueue(line);
  assert(line.parse("BLE:0:{\"v\":1}"));
  bridge.enqueue(line);
  assert(line.parse("BLE:0:{\"v\":2}\r"));
  bridge.enqueue(line);
  std::string messages[8];
  for (int tick = 0; tick < 50; ++tick) {
    bridge.send([&](uint16_t handle, const uint8_t* data, size_t len) {
      assert(handle < 8 && len <= 20 && len);
      if (!tick && handle == 0) return false;  // Retry this fragment unchanged.
      messages[handle].append(reinterpret_cast<const char*>(data), len);
      return true;
    });
  }
  assert(messages[0] == unicast + "\n{\"v\":2}\n");
  assert(messages[4] == "{\"v\":2}\n");
  assert(messages[6].empty());

  // Reused BLE handles must never expose another passenger's private reply.
  write(0, "{\"abandoned\":");
  assert(bridge.disconnect(0) == a);
  const auto fresh = bridge.connect(0);
  assert(fresh && fresh != a);
  bridge.subscribe(0, true);
  write(0, "false}\n{}\n");
  assert(requests.size() == 6 && requests.back() == std::to_string(fresh) + ":{}");
  assert(line.parse(("BLE:" + std::to_string(a) + ":private").c_str()));
  bridge.enqueue(line);
  bridge.send([](uint16_t, const uint8_t*, size_t) { assert(false); return true; });
  assert(bridge.disconnect(9) == 0);

  // While all three phones receive a long update, replace only waiting
  // telemetry. A private response starts after the existing line finishes.
  bridge.subscribe(6, true);
  std::memset(line.bytes, 'x', MaxReply);
  line.bytes[MaxReply] = '\n';
  line.size = MaxReply + 1;
  line.link = 0;
  bridge.enqueue(line);
  std::string received[8];
  auto capture = [&](uint16_t handle, const uint8_t* data, size_t size) {
    assert(handle < 8 && size && size <= FragmentSize);
    received[handle].append(reinterpret_cast<const char*>(data), size);
    return true;
  };
  bridge.send(capture);
  for (const char* update : {"BLE:0:old", "BLE:0:new", "BLE:2:private"}) {
    assert(line.parse(update));
    bridge.enqueue(line);
  }
  for (int tick = 0; tick < 40; ++tick) bridge.send(capture);
  const std::string snapshot = std::string(MaxReply, 'x') + "\n";
  assert(received[0] == snapshot + "new\n");
  assert(received[4] == snapshot + "private\nnew\n");
  assert(received[6] == snapshot + "new\n");
}
