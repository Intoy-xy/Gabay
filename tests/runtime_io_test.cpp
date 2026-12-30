#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

#include "../firmware/main_device/runtime_io.h"

struct Source {
  std::string data;
  std::size_t position = 0;

  int read() {
    return position == data.size() ? -1 : static_cast<unsigned char>(data[position++]);
  }
};

int main() {
  SerialLineBuffer<8> lines;
  Source source;
  std::vector<std::string> seen;
  auto capture = [&](const char* line) { seen.emplace_back(line); return true; };

  source.data = "CMD:";
  lines.drain(source, capture, 2);
  assert(source.position == 2 && seen.empty());
  lines.drain(source, capture, 16);
  assert(source.position == 4 && seen.empty());
  source.data += "OK\r\n";
  lines.drain(source, capture, 16);
  assert(seen == std::vector<std::string>{"CMD:OK\r"});

  source.data += "CMD:OVERFLOW\nB\n";
  lines.drain(source, capture, 32);
  assert((seen == std::vector<std::string>{"CMD:OK\r", "B"}));

  source.data += "partial";
  lines.drain(source, capture, 32);
  lines.reset();
  source.data += "C\n";
  lines.drain(source, capture, 32);
  assert(seen.back() == "C");

  const std::size_t afterC = source.position;
  source.data += "DIAG\nAFTER\n";
  lines.drain(source, [&](const char* line) { seen.emplace_back(line); return false; });
  assert(seen.back() == "DIAG");
  assert(source.position == afterC + 5);
  lines.drain(source, capture);
  assert(seen.back() == "AFTER");

  BuzzerFeedback buzzer;
  std::vector<bool> transitions;
  int finished = 0;
  auto pin = [&](bool high) { transitions.push_back(high); };
  auto notify = [&]() { ++finished; };
  assert(!buzzer.update(0, pin, notify));
  assert(buzzer.enqueue(2, 50, 40, true));
  assert(buzzer.enqueue(1, 25, 0));
  const std::uint32_t start = UINT32_MAX - 10;
  assert(buzzer.update(start, pin, notify));
  assert(buzzer.update(start + 49, pin, notify));
  assert((transitions == std::vector<bool>{true}));
  assert(buzzer.update(start + 50, pin, notify));
  assert(buzzer.update(start + 89, pin, notify));
  assert((transitions == std::vector<bool>{true, false}));
  assert(buzzer.update(start + 90, pin, notify));
  assert(buzzer.update(start + 140, pin, notify));
  assert((transitions == std::vector<bool>{true, false, true, false}));
  assert(finished == 1);
  assert(buzzer.update(start + 141, pin, notify));
  assert(buzzer.update(start + 166, pin, notify));
  assert(!buzzer.update(start + 167, pin, notify));
  assert((transitions == std::vector<bool>{true, false, true, false, true, false}));
  assert(finished == 1);
}
