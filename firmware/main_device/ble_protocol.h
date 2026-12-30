#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace gabay_ble {

constexpr unsigned MaxPhones = 3;
constexpr unsigned MaxRequest = 1024;
constexpr unsigned MaxReply = 650;
constexpr unsigned FragmentSize = 20;
constexpr unsigned MaxSerialLine = sizeof("BLE:65535:") + MaxReply + 1;  // optional CR, NUL

// UART downlink. Keep the wire bytes intact until all notifications have been sent.
struct Frame {
  uint16_t link;
  uint16_t size;
  uint8_t bytes[MaxReply + 1];

  bool parse(const char* line) {
    if (std::strncmp(line, "BLE:", 4) != 0) return false;
    const char* p = line + 4;
    uint32_t number = 0;
    if (*p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9') {
      number = number * 10 + (*p++ - '0');
      if (number > UINT16_MAX) return false;
    }
    if (*p++ != ':') return false;
    auto length = std::strlen(p);
    if (length && p[length - 1] == '\r') --length;
    if (!length || length > MaxReply || std::memchr(p, '\n', length) || std::memchr(p, '\r', length)) return false;
    link = static_cast<uint16_t>(number);
    size = length + 1;
    std::memcpy(bytes, p, length);
    bytes[length] = '\n';
    return true;
  }
};

// Access only on the NimBLE host task. A per-connection link ID isolates
// delayed laptop replies when the controller reuses a GATT handle.
class Bridge {
  struct Peer {
    uint16_t link = 0;
    uint16_t handle = 0;
    bool subscribed = false;
    char request[MaxRequest + 1];
    unsigned used = 0;
    bool invalid = false;

    // A new telemetry snapshot supersedes queued telemetry, never an in-flight
    // line or an individual API response.
    static constexpr unsigned QueueDepth = 3;
    Frame pending[QueueDepth];
    unsigned head = 0;
    unsigned count = 0;
    Frame latest;
    bool hasLatest = false;
    Frame sending;
    unsigned offset = 0;

    void clear() {
      used = head = count = offset = 0;
      invalid = hasLatest = false;
      sending.size = 0;
    }
  };
  Peer peers_[MaxPhones];
  uint32_t nextLink_ = 1;

  Peer* find(uint16_t handle) {
    for (auto& peer : peers_)
      if (peer.link && peer.handle == handle) return &peer;
    return nullptr;
  }

public:
  uint16_t connect(uint16_t handle) {
    if (nextLink_ > UINT16_MAX || find(handle)) return 0;
    for (auto& peer : peers_) {
      if (peer.link) continue;
      peer.clear();
      peer.subscribed = false;
      peer.handle = handle;
      peer.link = nextLink_++;
      return peer.link;
    }
    return 0;
  }

  uint16_t disconnect(uint16_t handle) {
    auto* peer = find(handle);
    if (!peer) return 0;
    const auto old = peer->link;
    peer->link = 0;
    peer->clear();
    return old;
  }

  void subscribe(uint16_t handle, bool enabled) {
    auto* peer = find(handle);
    if (!peer) return;
    peer->subscribed = enabled;
    if (!enabled) peer->clear();
  }

  template <typename Forward>
  void write(uint16_t handle, const uint8_t* data, size_t length, Forward forward) {
    auto* peer = find(handle);
    if (!peer || !peer->subscribed) return;
    for (size_t i = 0; i < length; ++i) {
      const uint8_t byte = data[i];
      if (byte == '\n') {
        if (peer->used && peer->request[peer->used - 1] == '\r') --peer->used;
        peer->request[peer->used] = '\0';
        // In particular, never allow a phone to inject a USB diagnostic command.
        if (!peer->invalid && peer->used >= 2 && peer->request[0] == '{' &&
            peer->request[peer->used - 1] == '}' && !std::strchr(peer->request, '\r')) {
          forward(peer->link, peer->request);
        }
        peer->used = 0;
        peer->invalid = false;
      } else if (byte == 0 || peer->used == MaxRequest) {
        peer->invalid = true;
      } else if (!peer->invalid) {
        peer->request[peer->used++] = static_cast<char>(byte);
      }
    }
  }

  void enqueue(const Frame& frame) {
    for (auto& peer : peers_) {
      if (!peer.link || !peer.subscribed) continue;
      if (frame.link == 0) {
        peer.latest = frame;
        peer.hasLatest = true;
      } else if (frame.link == peer.link && peer.count < Peer::QueueDepth) {
        peer.pending[(peer.head + peer.count) % Peer::QueueDepth] = frame;
        ++peer.count;
      }
    }
  }

  template <typename Notify>
  void send(Notify notify) {
    for (auto& peer : peers_) {
      if (!peer.link || !peer.subscribed) continue;
      if (!peer.sending.size) {
        if (peer.count) {
          peer.sending = peer.pending[peer.head];
          peer.head = (peer.head + 1) % Peer::QueueDepth;
          --peer.count;
        } else if (peer.hasLatest) {
          peer.sending = peer.latest;
          peer.hasLatest = false;
        } else continue;
        peer.offset = 0;
      }
      const unsigned remaining = peer.sending.size - peer.offset;
      const unsigned chunk = remaining > FragmentSize ? FragmentSize : remaining;
      if (notify(peer.handle, peer.sending.bytes + peer.offset, chunk)) {
        peer.offset += chunk;
        if (peer.offset == peer.sending.size) peer.sending.size = 0;
      }
    }
  }
};

}  // namespace gabay_ble
