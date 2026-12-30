#pragma once

#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>

// The REYAX acknowledges a configuration write before it is ready for the next.
// All waiting is represented as an elapsed time so the main loop keeps running.
class RadioStartup {
public:
  static constexpr uint32_t RetryMs = 10000;
  RadioStartup(const char* network, const char* address)
      : commands_{{"AT", nullptr}, {"AT+MODE=1", "AT+MODE?"},
                  {network, "AT+NETWORKID?"}, {address, "AT+ADDRESS?"},
                  {"AT+RSSI=1", "AT+RSSI?"}, {"AT+VER?", nullptr}, {"AT+UID?", nullptr}} {}

  void begin(uint32_t now) {
    phase_ = Phase::Warmup;
    since_ = now;
    step_ = attempts_ = 0;
    readingSetting_ = false;
    heardRadio_ = false;
    std::strcpy(version_, "N/A");
    std::strcpy(uid_, "N/A");
  }

  template <typename Send>
  void poll(uint32_t now, Send send) {
    const uint32_t elapsed = now - since_;
    switch (phase_) {
      case Phase::Ready: return;
      case Phase::Backoff:
        if (elapsed < RetryMs) return;
        step_ = attempts_ = 0;
        readingSetting_ = false;
        heardRadio_ = false;
        break;
      case Phase::Warmup:
        if (elapsed < 150) return;
        break;
      case Phase::Waiting:
        if (elapsed >= 1000) finishReply(now, false);
        return;
      case Phase::Settling:
        if (elapsed < 550) return;
        if (accepted_ || step_ >= VersionStep) {
          ++step_;
          attempts_ = 0;
          readingSetting_ = commands_[step_].readback != nullptr;
        } else if (!readingSetting_ && commands_[step_].readback != nullptr) {
          // A write may take effect even if its acknowledgement is lost.
          readingSetting_ = true;
        } else if (attempts_ >= 3) {
          since_ = now;
          phase_ = Phase::Backoff;
          return;
        } else {
          readingSetting_ = false;
        }
        break;
    }
    if (!readingSetting_) ++attempts_;
    since_ = now;
    phase_ = Phase::Waiting;
    const auto& command = commands_[step_];
    send(readingSetting_ ? command.readback : command.request);
  }

  void receive(uint32_t now, const char* line) {
    if (phase_ != Phase::Waiting) return;
    const bool error = std::strncmp(line, "+ERR", 4) == 0;
    bool accepted = false;
    bool settingReply = false;
    if (readingSetting_) {
      const char* expected = commands_[step_].request + 2;  // Skip "AT".
      const auto prefixLength = std::strlen(commands_[step_].readback) - 2;
      settingReply = std::strncmp(line, expected, prefixLength) == 0;
      accepted = std::strcmp(line, expected) == 0;
    } else if (step_ < VersionStep) {
      accepted = std::strcmp(line, "+OK") == 0;
    } else if (std::strncmp(line, step_ == VersionStep ? "+VER=" : "+UID=", 5) == 0) {
      char* destination = step_ == VersionStep ? version_ : uid_;
      std::strncpy(destination, line + 5, sizeof(version_) - 1);
      destination[sizeof(version_) - 1] = '\0';
      accepted = true;
    }
    if (accepted || settingReply || error) {
      heardRadio_ = true;
      finishReply(now, accepted);
    }
  }

  bool ready() const { return phase_ == Phase::Ready; }
  bool busy() const { return !ready() && phase_ != Phase::Backoff; }
  bool heardRadio() const { return heardRadio_; }
  const char* version() const { return version_; }
  const char* uid() const { return uid_; }
  const char* failedCommand() const { return commands_[step_].request; }

private:
  enum class Phase { Warmup, Waiting, Settling, Backoff, Ready };
  static constexpr uint8_t VersionStep = 5;
  void finishReply(uint32_t now, bool accepted) {
    since_ = now;
    accepted_ = accepted;
    // Version/UID are optional metadata. Configuration determines readiness.
    phase_ = step_ == VersionStep + 1 ? Phase::Ready : Phase::Settling;
  }
  struct Command {
    const char* request;
    const char* readback;
  };
  const Command commands_[7];
  Phase phase_ = Phase::Warmup;
  uint32_t since_ = 0;
  uint8_t step_ = 0, attempts_ = 0;
  bool accepted_ = false, heardRadio_ = false;
  bool readingSetting_ = false;
  char version_[96] = "N/A", uid_[96] = "N/A";
};

struct RadioRange {
  int stop, distance, rssi;
};

inline const char* skipRadioSpaces(const char* p) {
  while (*p == ' ' || *p == '\t') ++p;
  return p;
}

inline bool parseRadioRange(const char* line, RadioRange& out) {
  if (std::strncmp(line, "+ANCHOR_RCV=", 12) != 0) return false;
  const char* address = skipRadioSpaces(line + 12);
  const int stop = std::strncmp(address, "BEACON01", 8) == 0 ? 0 :
                   std::strncmp(address, "BEACON02", 8) == 0 ? 1 : -1;
  if (stop < 0) return false;
  const char* field = skipRadioSpaces(address + 8);
  if (*field != ',') return false;
  for (int i = 0; i < 2; ++i) {
    field = std::strchr(field + 1, ',');
    if (!field) return false;
  }
  field = skipRadioSpaces(field + 1);
  if (*field < '0' || *field > '9') return false;
  char* end;
  errno = 0;
  const long distance = std::strtol(field, &end, 10);
  if (errno == ERANGE || distance > INT_MAX) return false;
  field = skipRadioSpaces(end);
  if (std::strncmp(field, "cm", 2) == 0) field = skipRadioSpaces(field + 2);
  if (*field != ',' && *field != '\0') return false;
  int rssi = 0;
  if (*field == ',') {
    errno = 0;
    const long value = std::strtol(field + 1, &end, 10);
    if (errno != ERANGE && value >= INT_MIN && value <= INT_MAX) rssi = static_cast<int>(value);
  }
  out = {stop, static_cast<int>(distance), rssi};
  return true;
}

class RadioReply {
public:
  void clear() { size_ = 0; bytes_[0] = '\0'; truncated_ = false; }
  void append(const char* line) {
    if (size_) add("\r\n");
    add(line);
  }
  const char* text() const { return bytes_; }
  bool truncated() const { return truncated_; }
private:
  void add(const char* p) {
    while (*p && size_ < sizeof(bytes_) - 1) bytes_[size_++] = *p++;
    bytes_[size_] = '\0';
    if (*p) truncated_ = true;
  }
  char bytes_[256] = {};
  size_t size_ = 0;
  bool truncated_ = false;
};

template <typename Emit>
void printJsonString(Emit emit, const char* text) {
  emit('"');
  for (; *text; ++text) {
    const unsigned char c = static_cast<unsigned char>(*text);
    if (c == '"' || c == '\\') { emit('\\'); emit(c); }
    else if (c == '\n') { emit('\\'); emit('n'); }
    else if (c == '\r') { emit('\\'); emit('r'); }
    else if (c < 0x20) {
      const char* hex = "0123456789abcdef";
      for (char x : {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]}) emit(x);
    } else emit(c);
  }
  emit('"');
}
