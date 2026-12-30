/*
 * Gabay: Stationary Anchor / Beacon Firmware
 * Hardware: ESP32-C3 SuperMini + REYAX RYUW122_Lite UWB Transceiver
 *
 * Description:
 * Stationary reference node mounted at designated public transit stops:
 * - Beacon 1: Fuente Osmeña Circle (Address: BEACON01)
 * - Beacon 2: JY Square / Lahug Terminal (Address: BEACON02)
 *
 * Configuration:
 * In the REYAX command set, stationary responder nodes operate in Mode 0 (Tag/Responder)
 * with a shared Network ID ("LKALINGA") and a unique 8-character address.
 */

#include <Arduino.h>
#include <HWCDC.h>
#include "../reyax_at.h"

#define LED_PIN    8   // Onboard ESP32-C3 SuperMini Status LED

// Set to 2 on the Lahug board, or compile with -DBEACON_NUMBER=2.
#ifndef BEACON_NUMBER
#define BEACON_NUMBER 1
#endif
#if BEACON_NUMBER == 1
#define BEACON_ADDRESS "BEACON01"
// The original beacon PCB routes the radio UART to GPIO3 and GPIO2.
#define UWB_RX_PIN 3
#define UWB_TX_PIN 2
#elif BEACON_NUMBER == 2
#define BEACON_ADDRESS "BEACON02"
// The Lahug beacon uses the SuperMini's RX and TX header pins.
#define UWB_RX_PIN 20
#define UWB_TX_PIN 21
#else
#error "BEACON_NUMBER must be 1 or 2"
#endif
#define NETWORK_ID     "LKALINGA"

// Hardware Serial on ESP32-C3
HardwareSerial UWBSerial(1);

const char* failedCommand = nullptr;
String configReply;

void printBeaconStatus() {
  if (failedCommand != nullptr) {
    Serial.printf("[BEACON CONFIG FAILED] %s\n", failedCommand);
    Serial.printf("[AT LAST REPLY] %s\n", configReply.isEmpty() ? "timeout" : configReply.c_str());
  } else {
    Serial.println("[BEACON READY] Waiting for UWB ranging pulses from Main Device...");
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH); // Off for active-low LED, or on

  delay(2000);
  Serial.println("\n======================================");
  Serial.println("  Gabay - Stationary Beacon   ");
  Serial.printf ("  Configuring as: %s\n", BEACON_ADDRESS);
  Serial.println("======================================");

  // Initialize UWB UART at 115200 baud
  UWBSerial.begin(115200, SERIAL_8N1, UWB_RX_PIN, UWB_TX_PIN);
  delay(500);

  const char* config[] = {"AT", "AT+MODE=0", "AT+NETWORKID=" NETWORK_ID,
                          "AT+ADDRESS=" BEACON_ADDRESS, "AT+TAG_SEND=4,PONG"};
  for (const char* command : config) {
    if (!runReyaxSetupCommand(UWBSerial, command, configReply, &Serial)) {
      failedCommand = command;
      break;
    }
  }
  printBeaconStatus();
}

unsigned long lastBlink = 0;
bool ledState = false;

void loop() {
  // USB may connect after setup has printed the initial status.
  while (Serial.available()) {
    if (Serial.read() == '?') {
      Serial.printf("  Configuring as: %s\n", BEACON_ADDRESS);
      printBeaconStatus();
    }
  }

  // Echo any incoming UWB packets to Debug Serial
  if (UWBSerial.available()) {
    String incoming = UWBSerial.readStringUntil('\n');
    incoming.trim();
    if (incoming.length() > 0) {
      Serial.print("[UWB PULSE] ");
      Serial.println(incoming);
      // Fast blink on activity
      digitalWrite(LED_PIN, LOW);
      delay(20);
      digitalWrite(LED_PIN, HIGH);
    }
  }

  // Periodic heartbeat blink every 2 seconds
  if (millis() - lastBlink > 2000) {
    lastBlink = millis();
    ledState = !ledState;
    digitalWrite(LED_PIN, ledState ? LOW : HIGH);
  }
}
