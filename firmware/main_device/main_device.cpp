/*
 * ============================================================================
 * Gabay: Main Device (Onboard Vehicle Controller)
 * ============================================================================
 * Hardware: ESP32 DevKit + REYAX RYUW122_Lite UWB + ILI9488 LCD or SSD1306 OLED
 *
 * Pins:
 *   RYUW122_Lite UWB : RX2=GPIO16, TX2=GPIO17 (HardwareSerial2 @ 115200)
 *   SSD1306 OLED     : SDA=GPIO32, SCL=GPIO33 (I2C @ 0x3C / 0x3D)
 *   ILI9488 LCD      : HSPI SCK=14, MOSI=13, CS=27, DC=32, RESET=33
 *   PASSENGER Button : GPIO18 (INPUT_PULLUP, active-LOW)
 *   DROP OFF Button  : GPIO19 (INPUT_PULLUP, active-LOW)
 *   Active Buzzer    : GPIO23 (active-HIGH via Q1/R1 by default)
 *   Laptop Stream    : USB Serial (UART0 @ 115200 baud) — JSON telemetry & commands
 *
 * Key Architecture:
 *   - Dedicated display task keeps rendering off the UWB and button loop
 *   - REYAX RYUW122_Lite hardware UART2 ranging engine with AT command bridge
 *   - Two debounced buttons for navigation and hold-to-confirm actions
 *   - Repeating proximity beeps at 1–10 cm
 *   - Bench simulation engine (CMD:SIM_DIST) for end-to-end testing
 *   - High-speed JSON telemetry compatible with Gabay FastAPI processor
 *
 * License: MIT — Gabay Transit Platform
 * ============================================================================
 */

#include <Arduino.h>
#include <esp_system.h>
#include "ble_bridge.h"
#include "ble_protocol.h"
#include "uwb_service.h"
#include "uwb_distance.h"
#include "runtime_io.h"
#include "oled_ui.h"
#include "navigation.h"
#if LAKBAY_PRESENTATION_FIRMWARE
#include "presentation_frame.h"
#endif
// BUILD CONFIGURATION
// =============================================================================
#define FW_VERSION          "2.5.0"
#define DEVICE_NAME         "Gabay_MainDevice"

// TFT and OLED backends share the existing serial status fields.
#if LAKBAY_DISPLAY_TFT
constexpr bool displayUsesSpi = true;
#else
constexpr bool displayUsesSpi = false;
#endif

// Pin Definitions
#define PIN_RYUW_RX         16    // Serial2 RX <- RYUW122 TX
#define PIN_RYUW_TX         17    // Serial2 TX -> RYUW122 RX
#define PIN_BTN_PASS        18    // PASSENGER button (active-LOW)
#define PIN_BTN_DROP        19    // DROP OFF button (active-LOW)
#ifdef LAKBAY_OLED_LEGACY_PINS
#define PIN_SDA             21    // Earlier carrier's OLED connector
#define PIN_SCL             22
#else
#define PIN_SDA             32    // I2C SDA
#define PIN_SCL             33    // I2C SCL
#endif
#define PIN_BUZZER          23
#if defined(LAKBAY_BUZZER_ACTIVE_LOW) && LAKBAY_BUZZER_ACTIVE_LOW
constexpr uint8_t BUZZER_ON_LEVEL = LOW;
constexpr uint8_t BUZZER_OFF_LEVEL = HIGH;
// Short pulses reduce the time the external buzzer loads the 3.3 V supply.
constexpr unsigned long BEEP_ON_MS = 60;
#else
constexpr uint8_t BUZZER_ON_LEVEL = HIGH;
constexpr uint8_t BUZZER_OFF_LEVEL = LOW;
constexpr unsigned long BEEP_ON_MS = 180;
#endif

// UWB Configuration
#define NETWORK_ID          "LKALINGA"
#define DEVICE_ADDRESS      "MAINDEV1"
#define QUERY_INTERVAL_MS   60    // Round-robin period between beacon pings

constexpr int APPROACH_MAX_CM = 150;

constexpr unsigned long BEEP_PERIOD_MS = 630;
constexpr unsigned long BEEP_OFF_MS = BEEP_PERIOD_MS - BEEP_ON_MS;

// Telemetry Timing
#define HEARTBEAT_INTERVAL  2500  // Heartbeat every 2.5 seconds

using oled::PAGE_OVERVIEW;
using oled::PAGE_BEACON1;
using oled::PAGE_BEACON2;
using oled::PAGE_DRIVER;
using oled::PAGE_DIAGNOSTICS;
using oled::PAGE_SYSTEM;
using oled::VIEW_PASSENGER;
using oled::VIEW_DROP_OFF;
using oled::VIEW_ARRIVAL_B1;
using oled::VIEW_ARRIVAL_B2;

// Hardware instances
HardwareSerial   UWBSerial(2);
SerialLineBuffer<128> uwbInput;
#if LAKBAY_PRESENTATION_FIRMWARE
SerialLineBuffer<PresentationFrame::CommandCapacity> laptopInput;
PresentationFrame presentationFrame;
bool presentationEnabled = false;
#else
SerialLineBuffer<gabay_ble::MaxSerialLine> laptopInput;
constexpr bool presentationEnabled = false;
#endif

enum class UwbDiagnostic { None, Status, Raw };
UwbDiagnostic uwbDiagnostic = UwbDiagnostic::None;
unsigned long diagnosticStartedAt = 0;
char diagnosticCommand[192];
RadioReply diagnosticResponse;
bool diagnosticSent = false;
bool diagnosticOK = false;
RadioStartup radioStartup("AT+NETWORKID=" NETWORK_ID, "AT+ADDRESS=" DEVICE_ADDRESS);
bool bootReadyReported = false;

// =============================================================================
// DATA STRUCTURES
// =============================================================================
struct BeaconState {
  const char* address;
  UwbDistance distance;
  int         rssi;
  int         tally;
  int         phoneFreeTally;
};

BeaconState beacon1 = { "BEACON01", {}, 0, 0, 0 };
BeaconState beacon2 = { "BEACON02", {}, 0, 0, 0 };

// =============================================================================
// SYSTEM STATE
// =============================================================================
bool          phoneConnected    = false;
int           currentQueryIdx   = 0;        // 0=B1, 1=B2
unsigned long lastQueryTime     = 0;
unsigned long bootTime          = 0;

nav::Navigation navigation;
nav::Buttons input;

// Buzzer state
unsigned long lastBeepToggle    = 0;
bool          beepOn            = false;
bool          buzzerMuted       = false;
BuzzerFeedback feedbackChirps;

// Heartbeat
unsigned long lastHeartbeat     = 0;
uint32_t loopGapPeakUs = 0;

// Hardware status
bool          uwbReady          = false;

// Trip counter (session-local for display)
int           tripsThisSession  = 0;

// Bench simulation mode
bool          simulationActive  = false;

// =============================================================================
// FUNCTION DECLARATIONS
// =============================================================================
void serviceRadio(unsigned long now);
void queryNextBeacon();
void processUWBResponse(const RadioRange& range, unsigned long now);

void handleButtons();
void handleLaptopCommands();
void processCommand(const String& cmd);

void updateDisplay();
void updateBuzzer();
void sendHeartbeat();
void sendOledStats();
void startUwbDiagnostic(UwbDiagnostic kind, const char* command);
void serviceUwbDiagnostic(unsigned long now);
void reportFullDiagnostic(unsigned long uptime, bool uwbLive);

const char* proximityLabel(const UwbDistance& distance);
int totalPassengers();

// =============================================================================
// SETUP
// =============================================================================
void setup() {
  bootTime = millis();

  // Buffer telemetry on UART0 so ordinary replies release the loop promptly.
  Serial.setTxBufferSize(2048);
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);

  Serial.println();
  Serial.printf("{\"status\":\"booting\",\"device\":\"%s\",\"fw_ver\":\"%s\",\"reset_reason\":%u}\n",
                DEVICE_NAME, FW_VERSION, static_cast<unsigned>(esp_reset_reason()));

  // 2. GPIO Pin Setup
  pinMode(PIN_BTN_PASS,  INPUT_PULLUP);
  pinMode(PIN_BTN_DROP,  INPUT_PULLUP);
  digitalWrite(PIN_BUZZER, BUZZER_OFF_LEVEL);
  pinMode(PIN_BUZZER,    OUTPUT);
  input.begin(digitalRead(PIN_BTN_PASS) == LOW, digitalRead(PIN_BTN_DROP) == LOW);

  // TFT pins come from the selected build profile. Only the OLED uses SDA/SCL.
  oled::begin(PIN_SDA, PIN_SCL, FW_VERSION, NETWORK_ID);

  UWBSerial.begin(115200, SERIAL_8N1, PIN_RYUW_RX, PIN_RYUW_TX);
  const bool bleReady = gabay_ble::begin();
  Serial.printf("{\"ble_ready\":%s,\"name\":\"Gabay-17B\"}\n", bleReady ? "true" : "false");
  radioStartup.begin(millis());
}

// =============================================================================
// MAIN LOOP
// =============================================================================
void loop() {
  const uint32_t loopStartedUs = micros();
  static uint32_t previousLoopUs = loopStartedUs;
  const uint32_t loopGapUs = loopStartedUs - previousLoopUs;
  if (loopGapUs > loopGapPeakUs) loopGapPeakUs = loopGapUs;
  previousLoopUs = loopStartedUs;
  unsigned long now = millis();

  // --- 1. Read UWB Incoming Data (Non-blocking) ---
  serviceRadio(now);

  // --- 2. Round-Robin Beacon Ranging / Simulated Stream ---
  if (uwbDiagnostic == UwbDiagnostic::None && uwbReady && !simulationActive &&
      (now - lastQueryTime >= QUERY_INTERVAL_MS)) {
    queryNextBeacon();
    lastQueryTime = now;
  } else if (simulationActive && (now - lastQueryTime >= 250)) {
    if (beacon1.tally > 0 && beacon1.distance.filteredCm() > 0) {
      Serial.printf("{\"beacon\":\"BEACON01\",\"dist_cm\":%d,\"rssi\":-62,\"tally1\":%d,\"tally2\":%d}\n",
                    beacon1.distance.filteredCm(), beacon1.tally, beacon2.tally);
    }
    if (beacon2.tally > 0 && beacon2.distance.filteredCm() > 0) {
      Serial.printf("{\"beacon\":\"BEACON02\",\"dist_cm\":%d,\"rssi\":-68,\"tally1\":%d,\"tally2\":%d}\n",
                    beacon2.distance.filteredCm(), beacon1.tally, beacon2.tally);
    }
    lastQueryTime = now;
  }

  // Clear old samples when a stop is no longer needed or the signal expires.
  for (BeaconState* beacon : {&beacon1, &beacon2}) {
    if (beacon->tally <= 0) beacon->distance.reset();
    else if (!simulationActive) beacon->distance.expire(now);
  }

  // --- 4. Handle Inputs & Laptop Commands ---
  handleButtons();
  handleLaptopCommands();
  gabay_ble::forwardToLaptop();

  // --- 5. Acoustic Alerts ---
  updateBuzzer();

  // --- 6. Publish inputs for the display task ---
  if (!presentationEnabled) updateDisplay();

  // --- 7. Periodic Heartbeat Telemetry ---
  if (now - lastHeartbeat >= HEARTBEAT_INTERVAL) {
    sendHeartbeat();
    lastHeartbeat = now;
  }
  // Give core 1's idle task a tick; UART RX and button debounce do not need a busy loop.
  vTaskDelay(1);
}

// =============================================================================
// UWB SUBSYSTEM (REYAX RYUW122_Lite)
// =============================================================================

void serviceRadio(unsigned long now) {
  const bool wasBusy = radioStartup.busy();
  uwbInput.drain(UWBSerial, [now](char* raw) {
    const char* line = skipRadioSpaces(raw);
    char* end = raw + std::strlen(raw);
    while (end > line && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
    if (!*line) return true;

    if (std::strncmp(line, "+ANCHOR_RCV=", 12) == 0) {
      RadioRange range;
      if (parseRadioRange(line, range)) processUWBResponse(range, now);
    } else if (radioStartup.busy()) {
      radioStartup.receive(now, line);
    } else if (uwbDiagnostic != UwbDiagnostic::None && diagnosticSent) {
      if (std::strcmp(line, "+OK") == 0) diagnosticOK = true;
      if (uwbDiagnostic == UwbDiagnostic::Raw) diagnosticResponse.append(line);
    }
    return true;
  });

  if (uwbDiagnostic != UwbDiagnostic::None) {
    serviceUwbDiagnostic(now);
    return;
  }
  radioStartup.poll(now, [](const char* command) { UWBSerial.println(command); });
  uwbReady = radioStartup.ready();
  if (wasBusy && !radioStartup.busy()) {
    if (!uwbReady) Serial.printf("{\"uwb_setup_failed\":\"%s\"}\n", radioStartup.failedCommand());
    if (!bootReadyReported) {
      feedbackChirps.enqueue(2, 50, 40);
      const char* displayReady = oled::ready() ? "true" : "false";
      Serial.printf("{\"status\":\"ready\",\"mode\":\"INITIATOR\",\"fw_ver\":\"%s\","
                    "\"oled\":%s,\"display\":\"%s\",\"display_ready\":%s,"
                    "\"uwb\":%s,\"uwb_fw\":\"%s\",\"heap_free\":%u}\n",
                    FW_VERSION, displayReady, oled::controller(), displayReady, uwbReady ? "true" : "false",
                    radioStartup.version(), ESP.getFreeHeap());
      bootReadyReported = true;
    }
  }
}

void queryNextBeacon() {
  bool needB1 = (beacon1.tally > 0);
  bool needB2 = (beacon2.tally > 0);

  if (!needB1 && !needB2) return;

  if (currentQueryIdx == 0) {
    if (needB1) {
      UWBSerial.printf("AT+ANCHOR_SEND=%s,4,PING\r\n", beacon1.address);
    }
    currentQueryIdx = needB2 ? 1 : 0;
  } else {
    if (needB2) {
      UWBSerial.printf("AT+ANCHOR_SEND=%s,4,PING\r\n", beacon2.address);
    }
    currentQueryIdx = needB1 ? 0 : 1;
  }
}

void processUWBResponse(const RadioRange& range, unsigned long now) {
  BeaconState& target = range.stop == 0 ? beacon1 : beacon2;
  if (target.tally <= 0 || simulationActive || range.distance <= 0) return;

  target.distance.observe(range.distance, now);
  target.rssi = range.rssi;

  // Keep the radio measurement available for diagnostics and share the arrival decision.
  Serial.printf("{\"beacon\":\"%s\",\"dist_cm\":%d,\"filtered_cm\":%d,\"arrived\":%s,"
                "\"rssi\":%d,\"tally1\":%d,\"tally2\":%d}\n",
                target.address, range.distance, target.distance.filteredCm(),
                target.distance.arrived() ? "true" : "false",
                target.rssi, beacon1.tally, beacon2.tally);
}

// =============================================================================
// INPUT HANDLER
// =============================================================================

void recordStopSelection(BeaconState& stop, bool droppingOff) {
  if (droppingOff) {
    stop.tally--;
    stop.phoneFreeTally--;
    tripsThisSession++;
  } else {
    stop.tally++;
    stop.phoneFreeTally++;
  }
  Serial.printf("{\"event\":\"%s\",\"beacon\":\"%s\",\"tally1\":%d,\"tally2\":%d}\n",
                droppingOff ? "button_dropoff" : "button_passenger",
                stop.address, beacon1.tally, beacon2.tally);
  if (droppingOff) feedbackChirps.enqueue(2, 60, 50);
  else feedbackChirps.enqueue(1, 35, 0);
}

void handleButtons() {
  if (!presentationEnabled &&
      navigation.observe(beacon1.distance.arrived(), beacon2.distance.arrived(), oled::ready())) {
    input.discardUntilReleased();
  }
  const auto gesture = input.poll(digitalRead(PIN_BTN_PASS) == LOW,
                                  digitalRead(PIN_BTN_DROP) == LOW, millis());
  if (gesture == nav::Gesture::None) return;
#if LAKBAY_PRESENTATION_FIRMWARE
  if (presentationEnabled) {
    const char* name = nullptr;
    switch (gesture) {
      case nav::Gesture::PassengerTap: name = "passenger_tap"; break;
      case nav::Gesture::DropOffTap: name = "dropoff_tap"; break;
      case nav::Gesture::PassengerHold: name = "passenger_hold"; break;
      case nav::Gesture::DropOffHold: name = "dropoff_hold"; break;
      case nav::Gesture::None: break;
    }
    if (name) {
      Serial.printf("{\"event\":\"presentation_gesture\",\"gesture\":\"%s\",\"oled\":%s}\n",
                    name, oled::ready() ? "true" : "false");
    }
    return;
  }
#endif
  BeaconState& stop = navigation.selectedStop() == 0 ? beacon1 : beacon2;
  const auto effect = navigation.apply(gesture, stop.phoneFreeTally > 0 && stop.tally > 0);
  if (effect == nav::Effect::Board || effect == nav::Effect::DropOff) {
    recordStopSelection(stop, effect == nav::Effect::DropOff);
  } else if (effect == nav::Effect::PageChanged || effect == nav::Effect::SelectionChanged) {
    feedbackChirps.enqueue(1, 25, 0);
    if (effect == nav::Effect::PageChanged) {
      Serial.printf("{\"event\":\"nav_page\",\"page\":%d}\n", navigation.page());
    }
  }
}


// =============================================================================
// ACOUSTIC ALERT / BUZZER SUBSYSTEM
// =============================================================================

void updateBuzzer() {
  if (feedbackChirps.update(
        millis(),
        [](bool active) { digitalWrite(PIN_BUZZER, active ? BUZZER_ON_LEVEL : BUZZER_OFF_LEVEL); },
        [] { Serial.println("{\"ack\":\"test_buzzer\",\"status\":\"chirp_executed\"}"); })) {
    return;
  }

  const bool anyArrived = (beacon1.tally > 0 && beacon1.distance.arrived()) ||
                          (beacon2.tally > 0 && beacon2.distance.arrived());
  if (buzzerMuted || !anyArrived) {
    digitalWrite(PIN_BUZZER, BUZZER_OFF_LEVEL);
    beepOn = false;
    return;
  }

  const unsigned long now = millis();
  const unsigned long interval = beepOn ? BEEP_ON_MS : BEEP_OFF_MS;
  if (now - lastBeepToggle > interval) {
    lastBeepToggle = now;
    beepOn = !beepOn;
    digitalWrite(PIN_BUZZER, beepOn ? BUZZER_ON_LEVEL : BUZZER_OFF_LEVEL);
  }
}

// =============================================================================
// LAPTOP SERIAL PROTOCOL & DIAGNOSTIC INTERFACE
// =============================================================================

void handleLaptopCommands() {
  laptopInput.drain(Serial, [](char* text) {
    if (std::strncmp(text, "BLE:", 4) == 0) {
      gabay_ble::receiveFromLaptop(text);
      return false;
    }
#if LAKBAY_PRESENTATION_FIRMWARE
    static constexpr char displayCommand[] = "CMD:DISPLAY:";
    const std::size_t length = std::strlen(text);
    if (length && text[length - 1] == '\r') text[length - 1] = '\0';
    if (std::strncmp(text, displayCommand, sizeof(displayCommand) - 1) == 0) {
      // Decode a complete line before the worker can see any of its pixels.
      if (presentationEnabled && presentationFrame.accept(text + sizeof(displayCommand) - 1) &&
          oled::submitHostFrame(presentationFrame.frame(), presentationFrame.full())) {
        Serial.printf("{\"ack\":\"display_frame\",\"seq\":%u}\n",
                      static_cast<unsigned>(presentationFrame.sequence()));
      } else {
        Serial.println("{\"error\":\"invalid_display_frame\"}");
      }
      return false;
    }
#endif
    if (std::strlen(text) > 191) return false;
    static String cmd;
    cmd = text;
    cmd.trim();
    if (cmd.length() > 0) processCommand(cmd);
    return false;  // One command per tick also bounds large diagnostic replies.
  });
}

void processCommand(const String& cmd) {
#if LAKBAY_PRESENTATION_FIRMWARE
  if (cmd == "CMD:PRESENTATION") {
    if (!presentationEnabled) input.discardUntilReleased();
    presentationEnabled = true;
    Serial.println("{\"ack\":\"presentation\",\"enabled\":true}");
    return;
  }
  if (presentationEnabled && cmd == "CMD:PRESENTATION:CHIRP") {
    feedbackChirps.enqueue(1, 35, 0);
    return;
  }
#endif
  if (cmd == "CMD:LINK") {
    if (bootReadyReported) Serial.println("{\"status\":\"ready\",\"device\":\"" DEVICE_NAME "\"}");
  }
  else if (cmd == "CMD:PIN:B1") {
    beacon1.tally++;
    feedbackChirps.enqueue(1, 35, 0);
    Serial.printf("{\"ack\":\"pin_b1\",\"tally1\":%d,\"tally2\":%d}\n", beacon1.tally, beacon2.tally);
  }
  else if (cmd == "CMD:PIN:B2") {
    beacon2.tally++;
    feedbackChirps.enqueue(1, 35, 0);
    Serial.printf("{\"ack\":\"pin_b2\",\"tally1\":%d,\"tally2\":%d}\n", beacon1.tally, beacon2.tally);
  }
  else if (cmd.startsWith("CMD:DROPOFF:B1")) {
    if (beacon1.tally > 0) beacon1.tally--;
    beacon1.phoneFreeTally = min(beacon1.phoneFreeTally, beacon1.tally);
    feedbackChirps.enqueue(2, 50, 40);
    Serial.printf("{\"ack\":\"dropoff_b1\",\"tally1\":%d,\"tally2\":%d}\n", beacon1.tally, beacon2.tally);
  }
  else if (cmd.startsWith("CMD:DROPOFF:B2")) {
    if (beacon2.tally > 0) beacon2.tally--;
    beacon2.phoneFreeTally = min(beacon2.phoneFreeTally, beacon2.tally);
    feedbackChirps.enqueue(2, 50, 40);
    Serial.printf("{\"ack\":\"dropoff_b2\",\"tally1\":%d,\"tally2\":%d}\n", beacon1.tally, beacon2.tally);
  }
  else if (cmd.startsWith("CMD:SET_TALLY:")) {
    // The two phone-free counts are optional for older servers.
    int sep = cmd.indexOf(':', 14);
    if (sep > 0) {
      int phoneFreeStart = cmd.indexOf(':', sep + 1);
      int phoneFreeSep = phoneFreeStart < 0 ? -1 : cmd.indexOf(':', phoneFreeStart + 1);
      beacon1.tally = cmd.substring(14, sep).toInt();
      beacon2.tally = phoneFreeStart < 0 ? cmd.substring(sep + 1).toInt() :
                      cmd.substring(sep + 1, phoneFreeStart).toInt();
      if (phoneFreeSep > 0) {
        beacon1.phoneFreeTally = cmd.substring(phoneFreeStart + 1, phoneFreeSep).toInt();
        beacon2.phoneFreeTally = cmd.substring(phoneFreeSep + 1).toInt();
      }
      beacon1.phoneFreeTally = constrain(beacon1.phoneFreeTally, 0, beacon1.tally);
      beacon2.phoneFreeTally = constrain(beacon2.phoneFreeTally, 0, beacon2.tally);
      Serial.printf("{\"ack\":\"set_tally\",\"tally1\":%d,\"tally2\":%d}\n", beacon1.tally, beacon2.tally);
    }
  }
  else if (cmd.startsWith("CMD:SIM_DIST:")) {
    // Format: CMD:SIM_DIST:<b1_cm>:<b2_cm>
    // Allows bench testing proximity zones without active beacons
    int sep = cmd.indexOf(':', 13);
    if (sep > 0) {
      simulationActive = true;
      beacon1.distance.setSimulated(cmd.substring(13, sep).toInt());
      beacon2.distance.setSimulated(cmd.substring(sep + 1).toInt());
      Serial.printf("{\"ack\":\"sim_dist\",\"b1_cm\":%d,\"b2_cm\":%d,\"b1_zone\":\"%s\",\"b2_zone\":\"%s\"}\n",
                    beacon1.distance.filteredCm(), beacon2.distance.filteredCm(),
                    proximityLabel(beacon1.distance), proximityLabel(beacon2.distance));
    }
  }
  else if (cmd.startsWith("CMD:SIM_STOP")) {
    simulationActive = false;
    beacon1.distance.reset();
    beacon2.distance.reset();
    Serial.println("{\"ack\":\"sim_stop\",\"status\":\"resumed_hardware_ranging\"}");
  }
  else if (cmd.startsWith("CMD:RESET")) {
    beacon1.tally = 0;
    beacon2.tally = 0;
    beacon1.phoneFreeTally = 0;
    beacon2.phoneFreeTally = 0;
    beacon1.distance.reset();
    beacon2.distance.reset();
    simulationActive = false;
    navigation.reset();
    input.discardUntilReleased();
    tripsThisSession = 0;
    Serial.println("{\"ack\":\"reset\",\"tally1\":0,\"tally2\":0}");
  }
  else if (cmd.startsWith("CMD:PHONE:")) {
    phoneConnected = (cmd.substring(10).toInt() == 1);
    Serial.printf("{\"ack\":\"phone\",\"connected\":%s}\n", phoneConnected ? "true" : "false");
  }
  else if (cmd.startsWith("CMD:HEARTBEAT")) {
    sendHeartbeat();
  }
  else if (cmd == "CMD:OLED:STATS") {
    sendOledStats();
  }
  else if (cmd == "CMD:OLED:RESYNC") {
    if (!presentationEnabled) updateDisplay();
    oled::requestResync();
    Serial.println("{\"ack\":\"oled_resync_queued\"}");
  }
  else if (cmd.startsWith("CMD:STATUS") || cmd.startsWith("CMD:TEST:ALL")) {
    startUwbDiagnostic(UwbDiagnostic::Status, "AT");
  }
  else if (cmd.startsWith("CMD:TEST:BUZZER")) {
    if (!feedbackChirps.enqueue(3, 80, 50, true)) {
      Serial.println("{\"ack\":\"test_buzzer\",\"status\":\"busy\"}");
    }
  }
  else if (cmd.startsWith("CMD:TEST:BUTTONS")) {
    Serial.printf("{\"ack\":\"test_buttons\",\"btn_pass\":%d,\"btn_drop\":%d}\n",
                  digitalRead(PIN_BTN_PASS) == LOW ? 1 : 0,
                  digitalRead(PIN_BTN_DROP) == LOW ? 1 : 0);
  }
  else if (cmd.startsWith("CMD:TEST:UWB:")) {
    // Raw AT command bridge: CMD:TEST:UWB:AT+VER?
    startUwbDiagnostic(UwbDiagnostic::Raw, cmd.c_str() + 13);
  }
  else if (cmd.startsWith("CMD:PAGE:")) {
    oled::View page;
    if (nav::parsePage(cmd.c_str() + 9, page)) {
      navigation.setPage(page);
      Serial.printf("{\"ack\":\"page\",\"current_page\":%d}\n", navigation.page());
    } else {
      Serial.println("{\"error\":\"invalid_page\"}");
    }
  }
  else {
    Serial.printf("{\"error\":\"unknown_cmd\",\"cmd\":\"%s\"}\n", cmd.c_str());
  }
}

void startUwbDiagnostic(UwbDiagnostic kind, const char* command) {
  if (radioStartup.busy() || uwbDiagnostic != UwbDiagnostic::None) {
    if (kind == UwbDiagnostic::Status) {
      reportFullDiagnostic((millis() - bootTime) / 1000, radioStartup.busy() && radioStartup.heardRadio());
    } else {
      Serial.println("{\"ack\":\"test_uwb\",\"status\":\"busy\"}");
    }
    return;
  }
  diagnosticResponse.clear();
  std::strncpy(diagnosticCommand, command, sizeof(diagnosticCommand) - 1);
  diagnosticCommand[sizeof(diagnosticCommand) - 1] = '\0';
  diagnosticSent = diagnosticOK = false;
  uwbDiagnostic = kind;
}

void serviceUwbDiagnostic(unsigned long now) {
  if (!diagnosticSent) {
    // Allow the last ranging command a response slot. Its unsolicited range
    // packet still updates the application while this diagnostic is active.
    if (uwbReady && now - lastQueryTime < QUERY_INTERVAL_MS) return;
    UWBSerial.println(diagnosticCommand);
    diagnosticStartedAt = now;
    diagnosticSent = true;
    return;
  }

  const bool reportingStatus = uwbDiagnostic == UwbDiagnostic::Status;
  const unsigned long diagnosticWindow = reportingStatus ? 170 : 250;
  if (now - diagnosticStartedAt < diagnosticWindow) return;

  uwbDiagnostic = UwbDiagnostic::None;
  if (reportingStatus) {
    reportFullDiagnostic((now - bootTime) / 1000, diagnosticOK);
  } else {
    auto emit = [](char c) { Serial.write(static_cast<uint8_t>(c)); };
    Serial.print("{\"ack\":\"test_uwb\",\"cmd\":");
    printJsonString(emit, diagnosticCommand);
    Serial.print(",\"resp\":");
    printJsonString(emit, diagnosticResponse.text());
    if (diagnosticResponse.truncated()) Serial.print(",\"truncated\":true");
    Serial.println('}');
  }
}

void reportFullDiagnostic(unsigned long uptime, bool uwbLive) {
  const auto panel = oled::stats();
  const unsigned int panelAddress = panel.address;
  const char* displayReady = oled::ready() ? "true" : "false";

  Serial.printf("{\"diagnostic\":true,\"fw\":\"%s\",\"uptime_s\":%lu,\"heap_free\":%u,"
                "\"oled\":%s,\"oled_addr\":\"0x%02X\",\"oled_i2c_hz\":%u,\"oled_write_errors\":%u,"
                "\"display\":\"%s\",\"display_ready\":%s,\"display_clock_hz\":%u,"
                "\"uwb_ready\":%s,\"uwb_live\":%s,\"uwb_probe_busy\":%s,"
                "\"uwb_fw\":\"%s\",\"uwb_uid\":\"%s\","
                "\"btn_pass\":%d,\"btn_drop\":%d,"
                "\"b1_tally\":%d,\"b2_tally\":%d,\"b1_cm\":%d,\"b2_cm\":%d}\n",
                FW_VERSION, uptime, ESP.getFreeHeap(),
                displayReady,
                panelAddress,
                displayUsesSpi ? 0U : static_cast<unsigned int>(panel.clockHz),
                static_cast<unsigned int>(panel.writeErrors),
                oled::controller(), displayReady, static_cast<unsigned int>(panel.clockHz),
                uwbReady  ? "true" : "false",
                uwbLive   ? "true" : "false",
                radioStartup.busy() || uwbDiagnostic != UwbDiagnostic::None ? "true" : "false",
                radioStartup.version(), radioStartup.uid(),
                digitalRead(PIN_BTN_PASS) == LOW ? 1 : 0,
                digitalRead(PIN_BTN_DROP) == LOW ? 1 : 0,
                beacon1.tally, beacon2.tally,
                beacon1.distance.filteredCm(), beacon2.distance.filteredCm());
}

void sendHeartbeat() {
  unsigned long uptime = (millis() - bootTime) / 1000;
  const char* displayReady = oled::ready() ? "true" : "false";
  Serial.printf("{\"heartbeat\":true,\"uptime_s\":%lu,\"tally1\":%d,\"tally2\":%d,"
                "\"b1_cm\":%d,\"b2_cm\":%d,\"b1_rssi\":%d,\"b2_rssi\":%d,"
                "\"phone\":%s,\"uwb\":%s,\"oled\":%s,\"trips\":%d,"
                "\"display\":\"%s\",\"display_ready\":%s,"
                "\"b1_zone\":\"%s\",\"b2_zone\":\"%s\",\"page\":%d,\"view\":%d,\"sim\":%s}\n",
                uptime, beacon1.tally, beacon2.tally,
                beacon1.distance.filteredCm(), beacon2.distance.filteredCm(),
                beacon1.rssi, beacon2.rssi,
                phoneConnected ? "true" : "false",
                uwbReady       ? "true" : "false",
                displayReady, tripsThisSession,
                oled::controller(), displayReady,
                proximityLabel(beacon1.distance),
                proximityLabel(beacon2.distance),
                navigation.page(), navigation.view(),
                simulationActive ? "true" : "false");
}

// =============================================================================
// DISPLAY SCENE SNAPSHOT
// =============================================================================

void copyVisibleStop(oled::Stop& target, const BeaconState& stop, bool detail = false) {
  target.tally = stop.tally;
  target.distanceCm = stop.distance.displayCm();
  if (detail && target.distanceCm > 0) {
    target.rssi = stop.rssi;
    target.zone = proximityLabel(stop.distance);
  }
}

void updateDisplay() {
  oled::Scene scene;
  scene.view = navigation.view();
  scene.phoneConnected = phoneConnected;

  switch (scene.view) {
    case VIEW_PASSENGER:
    case VIEW_DROP_OFF:
      scene.selectedStop = navigation.selectedStop();
      if (scene.view == VIEW_DROP_OFF) {
        scene.stops[0].tally = beacon1.phoneFreeTally;
        scene.stops[1].tally = beacon2.phoneFreeTally;
      }
      break;
    case PAGE_OVERVIEW:
      copyVisibleStop(scene.stops[0], beacon1);
      copyVisibleStop(scene.stops[1], beacon2);
      scene.totalPassengers = totalPassengers();
      break;
    case PAGE_BEACON1:
      copyVisibleStop(scene.stops[0], beacon1, true);
      break;
    case PAGE_BEACON2:
      copyVisibleStop(scene.stops[1], beacon2, true);
      break;
    case VIEW_ARRIVAL_B1:
      copyVisibleStop(scene.stops[0], beacon1);
      break;
    case VIEW_ARRIVAL_B2:
      copyVisibleStop(scene.stops[1], beacon2);
      break;
    case PAGE_DRIVER:
      scene.totalPassengers = totalPassengers();
      scene.trips = tripsThisSession;
      break;
    case PAGE_DIAGNOSTICS:
      scene.address = oled::address();
      scene.uwbReady = uwbReady;
      scene.beepOn = beepOn;
      scene.passPressed = input.passPressed();
      scene.dropPressed = input.dropPressed();
      break;
    case PAGE_SYSTEM: {
      static uint32_t sampledAt = UINT32_MAX;
      static uint32_t freeHeap = 0;
      scene.uptime = (millis() - bootTime) / 1000;
      if (sampledAt != scene.uptime) {
        sampledAt = scene.uptime;
        freeHeap = ESP.getFreeHeap();
      }
      scene.freeHeap = freeHeap;
      break;
    }
    default: break;
  }
  oled::submit(scene);
}

void sendOledStats() {
  const auto data = oled::stats();
  Serial.printf("{\"oled_stats\":true,\"controller\":\"%s\",\"address\":\"0x%02X\","
                "\"i2c_hz\":%u,\"spi_hz\":%u,\"display_ready\":%s,"
                "\"write_errors\":%u,\"last_wire_error\":%u,\"maintenance_refreshes\":%u,"
                "\"fps\":%u,\"animation_fps_x10\":%u,"
                "\"presented\":%u,\"dropped\":%u,\"frame_spikes\":%u,"
                "\"render_us\":%u,\"render_peak_us\":%u,\"transfer_us\":%u,"
                "\"transfer_peak_us\":%u,\"transfer_bytes\":%u,\"stack_free_bytes\":%u,"
                "\"heap_free\":%u,\"heap_min_free\":%u,\"heap_largest_block\":%u,"
                "\"loop_stack_free_bytes\":%u,\"loop_gap_peak_us\":%u,\"failed_bus_lines\":%u,"
                "\"reset_reason\":%u}\n",
                oled::controller(), static_cast<unsigned>(data.address),
                displayUsesSpi ? 0U : static_cast<unsigned>(data.clockHz),
                displayUsesSpi ? static_cast<unsigned>(data.clockHz) : 0U,
                oled::ready() ? "true" : "false", static_cast<unsigned>(data.writeErrors),
                static_cast<unsigned>(data.lastWireError), static_cast<unsigned>(data.maintenanceRefreshes),
                static_cast<unsigned>(data.fps), static_cast<unsigned>(data.animationFpsX10),
                static_cast<unsigned>(data.framesPresented), static_cast<unsigned>(data.framesDropped),
                static_cast<unsigned>(data.frameSpikes), static_cast<unsigned>(data.renderUs),
                static_cast<unsigned>(data.renderPeakUs), static_cast<unsigned>(data.transferUs),
                static_cast<unsigned>(data.transferPeakUs), static_cast<unsigned>(data.transferBytes),
                static_cast<unsigned>(data.stackFreeBytes), ESP.getFreeHeap(), ESP.getMinFreeHeap(),
                ESP.getMaxAllocHeap(), static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                static_cast<unsigned>(loopGapPeakUs), static_cast<unsigned>(data.failedBusLines),
                static_cast<unsigned>(esp_reset_reason()));
}

// =============================================================================
// UTILITIES
// =============================================================================

int totalPassengers() {
  return beacon1.tally + beacon2.tally;
}

const char* proximityLabel(const UwbDistance& distance) {
  if (distance.arrived()) return "ARRIVED";
  if (distance.filteredCm() <= 0) return "SEARCH";
  if (distance.filteredCm() <= APPROACH_MAX_CM) return "APPROACH";
  return "FAR";
}
