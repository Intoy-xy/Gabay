#pragma once

#include <Arduino.h>

constexpr unsigned long REYAX_SETUP_TIMEOUT_MS = 1000;
constexpr unsigned long REYAX_SETUP_GAP_MS = 550;
constexpr unsigned int REYAX_SETUP_ATTEMPTS = 3;

inline bool readReyaxReply(Stream& radio, const char* expected, bool exact,
                          String& reply, Print* log = nullptr) {
  char line[96];
  size_t length = 0;
  bool overflow = false;
  reply = "";
  const unsigned long started = millis();

  while (millis() - started < REYAX_SETUP_TIMEOUT_MS) {
    const int byte = radio.read();
    if (byte < 0) {
      delay(1);
      continue;
    }
    if (byte != '\n') {
      if (length < sizeof(line) - 1) {
        line[length++] = static_cast<char>(byte);
      } else {
        overflow = true;
      }
      continue;
    }

    line[length] = '\0';
    const bool complete = !overflow;
    length = 0;
    overflow = false;
    if (!complete) continue;

    String received(line);
    received.trim();
    if (received.isEmpty()) continue;
    reply = received;
    if (log != nullptr) {
      log->print("[AT RECV] ");
      log->println(reply);
    }
    if (exact ? reply == expected : reply.startsWith(expected)) return true;
    if (reply.startsWith("+ERR")) return false;
  }
  return false;
}

inline bool runReyaxSetupCommand(Stream& radio, const char* command,
                                 String& reply, Print* log = nullptr) {
  for (unsigned int attempt = 0; attempt < REYAX_SETUP_ATTEMPTS; ++attempt) {
    // Discard any reply that arrived after the previous transaction timed out.
    for (int pending = radio.available(); pending > 0; --pending) radio.read();
    if (log != nullptr) {
      log->print("[AT SENT] ");
      log->println(command);
    }
    radio.println(command);
    const bool accepted = readReyaxReply(radio, "+OK", true, reply, log);
    // On the installed radio, configuration writes are still settling after +OK.
    delay(REYAX_SETUP_GAP_MS);
    if (accepted) return true;
  }
  return false;
}
