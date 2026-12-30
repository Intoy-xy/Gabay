#include <cassert>
#include <cstdint>
#include <string>
#include <vector>
#include "../firmware/main_device/uwb_service.h"

int main() {
  RadioStartup radio("AT+NETWORKID=LKALINGA", "AT+ADDRESS=MAINDEV1");
  std::vector<std::string> sent;
  auto send = [&](const char* command) { sent.emplace_back(command); };
  // A radio with persisted settings should start without rewriting them.
  radio.begin(0);
  radio.poll(150, send);
  assert(sent.back() == "AT");
  radio.receive(150, "+OK");
  radio.poll(700, send);
  assert(sent.back() == "AT+MODE?");
  radio.receive(700, "+MODE=1");
  radio.poll(1250, send);
  assert(sent.back() == "AT+NETWORKID?");
  radio.receive(1250, "+NETWORKID=LKALINGA");
  radio.poll(1800, send);
  assert(sent.back() == "AT+ADDRESS?");
  radio.receive(1800, "+ADDRESS=MAINDEV1");
  radio.poll(2350, send);
  assert(sent.back() == "AT+RSSI?");
  radio.receive(2350, "+RSSI=1");
  radio.poll(2900, send);
  assert(sent.back() == "AT+VER?");
  radio.receive(2900, "+VER=RYUW122_V1.0.21");
  radio.poll(3450, send);
  assert(sent.back() == "AT+UID?");
  radio.receive(3450, "+UID=abc");
  assert(radio.ready());
  sent.clear();

  uint32_t now = UINT32_MAX - 100;
  radio.begin(now);
  radio.poll(now + 149, send);
  assert(sent.empty());
  now += 150;
  auto exchange = [&](const char* command, const char* reply) {
    radio.poll(now, send);
    assert(sent.back() == command && radio.busy());
    radio.receive(now, "+ANCHOR_RCV=BEACON01,4,PONG,40cm,-55");
    if (reply != nullptr) {
      radio.receive(now, reply);
    } else {
      now += 1000;
      radio.poll(now, send);
    }
    const auto count = sent.size();
    radio.poll(now + 549, send);
    assert(sent.size() == count);
    now += 550;
  };
  exchange("AT", "+OK");
  exchange("AT+MODE?", "+MODE=0");
  exchange("AT+MODE=1", "+OK");
  exchange("AT+NETWORKID?", "+NETWORKID=OTHER123");
  exchange("AT+NETWORKID=LKALINGA", nullptr);
  exchange("AT+NETWORKID?", "+NETWORKID=LKALINGA");
  exchange("AT+ADDRESS?", "+ADDRESS=MAINDEV1");
  exchange("AT+RSSI?", "+RSSI=1");
  exchange("AT+VER?", "+VER=v123");
  exchange("AT+UID?", "+UID=abc");
  assert(radio.ready() && !radio.busy());
  assert(std::string(radio.version()) == "v123" && std::string(radio.uid()) == "abc");

  radio.begin(0);
  sent.clear();
  now = 150;
  for (int i = 0; i < 3; ++i) {
    radio.poll(now, send);
    assert(sent.size() == static_cast<unsigned>(i + 1));
    radio.poll(now + 1000, send);
    radio.poll(now + 1549, send);
    assert(radio.busy());
    now += 1550;
  }
  radio.poll(now, send);
  assert(!radio.busy() && !radio.ready() && std::string(radio.failedCommand()) == "AT");
  radio.poll(now + RadioStartup::RetryMs - 1, send);
  assert(sent.size() == 3);
  radio.poll(now + RadioStartup::RetryMs, send);
  assert(radio.busy() && sent.size() == 4 && sent.back() == "AT");
  radio.receive(now + RadioStartup::RetryMs, "+ERR=1");
  radio.poll(now + RadioStartup::RetryMs + 549, send);
  assert(sent.size() == 4);
  radio.poll(now + RadioStartup::RetryMs + 550, send);
  assert(sent.size() == 5 && sent.back() == "AT");

  radio.begin(0);
  sent.clear();
  now = 150;
  exchange("AT", "+OK");
  exchange("AT+MODE?", "+MODE=1");
  exchange("AT+NETWORKID?", "+NETWORKID=LKALINGB");
  for (int attempt = 0; attempt < 3; ++attempt) {
    exchange("AT+NETWORKID=LKALINGA", "+ERR=4");
    exchange("AT+NETWORKID?", "+NETWORKID=LKALINGB");
  }
  radio.poll(now, send);
  assert(!radio.ready() && !radio.busy());
  assert(std::string(radio.failedCommand()) == "AT+NETWORKID=LKALINGA");

  RadioRange range{};
  assert(parseRadioRange("+ANCHOR_RCV= BEACON02 ,4,PONG, 42cm,-68", range));
  assert(range.stop == 1 && range.distance == 42 && range.rssi == -68);
  assert(parseRadioRange("+ANCHOR_RCV=BEACON01,4,PONG,245", range));
  assert(range.stop == 0 && range.distance == 245 && range.rssi == 0);
  assert(!parseRadioRange("+ANCHOR_RCV=BEACON01,4,PONG,999999999999cm,-3", range));
  assert(!parseRadioRange("+ANCHOR_RCV=BEACON03,4,PONG,15cm", range));
  assert(!parseRadioRange("+ANCHOR_RCV=BEACON01,4,PONG,3a", range));

  RadioReply reply;
  reply.append("+VER=v1"); reply.append("A\"B\\C");
  std::string json;
  printJsonString([&](char c) { json += c; }, reply.text());
  assert(json == "\"+VER=v1\\r\\nA\\\"B\\\\C\"");
  for (int i = 0; i < 1200; ++i) reply.append("+ABCDE");
  assert(strlen(reply.text()) < 256 && reply.truncated());
  reply.clear();
  assert(!reply.truncated() && !*reply.text());
}
