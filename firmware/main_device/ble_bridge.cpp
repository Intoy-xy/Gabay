#include "ble_bridge.h"
#include "ble_protocol.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <nimble/porting/nimble/include/nimble/nimble_port.h>

namespace gabay_ble {
namespace {

constexpr char Service[] = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
constexpr char Rx[] = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
constexpr char Tx[] = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";
static_assert(CONFIG_BT_NIMBLE_MAX_CONNECTIONS >= MaxPhones, "The demo needs three BLE links");

struct Request {
  uint16_t length;
  char line[sizeof("BLE:65535:\n") + MaxRequest];
};

// Only the Arduino task accesses Serial. The NimBLE task owns all peer state,
// including the send callback, so a disconnect cannot redirect a partial reply.
QueueHandle_t fromPhones = nullptr;
QueueHandle_t fromLaptop = nullptr;
Bridge bridge;
NimBLECharacteristic* tx = nullptr;
ble_npl_callout pump;

void queueRequest(uint16_t link, const char* line) {
  static Request request;
  request.length = std::snprintf(request.line, sizeof(request.line), "BLE:%u:%s\n", unsigned(link), line);
  if (request.length < sizeof(request.line)) xQueueSend(fromPhones, &request, 0);
}

class Phones : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* server, NimBLEConnInfo& info) override {
    if (!bridge.connect(info.getConnHandle())) {
      server->disconnect(info.getConnHandle());
    } else if (server->getConnectedCount() < MaxPhones) {
      NimBLEDevice::startAdvertising();
    }
  }

  void onDisconnect(NimBLEServer*, NimBLEConnInfo& info, int) override {
    const uint16_t link = bridge.disconnect(info.getConnHandle());
    if (link) queueRequest(link, "DISCONNECT");
  }
} phones;

class Channel : public NimBLECharacteristicCallbacks {
  void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& info, uint16_t mode) override {
    bridge.subscribe(info.getConnHandle(), (mode & 1) != 0);
  }

  void onWrite(NimBLECharacteristic* rx, NimBLEConnInfo& info) override {
    const auto value = rx->getValue();
    bridge.write(info.getConnHandle(), value.data(), value.size(), queueRequest);
  }
} channel;

void sendNotifications(ble_npl_event*) {
  static Frame message;
  for (unsigned i = 0; i < 8 && xQueueReceive(fromLaptop, &message, 0) == pdTRUE; ++i) {
    bridge.enqueue(message);
  }
  bridge.send([](uint16_t handle, const uint8_t* data, size_t size) {
    return tx->notify(data, size, handle);
  });
  ble_npl_callout_reset(&pump, ble_npl_time_ms_to_ticks32(4));
}

}  // namespace

bool begin() {
  fromPhones = xQueueCreate(6, sizeof(Request));
  fromLaptop = xQueueCreate(8, sizeof(Frame));
  if (!fromPhones || !fromLaptop || !NimBLEDevice::init("Gabay-17B")) return false;
  auto* server = NimBLEDevice::createServer();
  if (!server) return false;
  server->setCallbacks(&phones, false);
  server->advertiseOnDisconnect(true);
  auto* service = server->createService(Service);
  if (!service) return false;
  auto* rx = service->createCharacteristic(Rx, NIMBLE_PROPERTY::WRITE, FragmentSize);
  tx = service->createCharacteristic(Tx, NIMBLE_PROPERTY::NOTIFY, FragmentSize);
  if (!rx || !tx) return false;
  rx->setCallbacks(&channel);
  tx->setCallbacks(&channel);
  if (!service->start()) return false;

  // iOS service-filtered discovery requires the UUID in the primary advertisement.
  auto* adv = NimBLEDevice::getAdvertising();
  adv->enableScanResponse(true);
  if (!adv->addServiceUUID(Service) || !adv->setName("Gabay-17B")) return false;
  if (ble_npl_callout_init(&pump, nimble_port_get_dflt_eventq(), sendNotifications, nullptr) != 0 ||
      ble_npl_callout_reset(&pump, ble_npl_time_ms_to_ticks32(4)) != 0) return false;
  return adv->start();
}

void receiveFromLaptop(const char* text) {
  static Frame frame;
  if (fromLaptop && frame.parse(text)) xQueueSend(fromLaptop, &frame, 0);
}

void forwardToLaptop() {
  static Request packet;
  if (fromPhones && uxQueueMessagesWaiting(fromPhones) &&
      Serial.availableForWrite() >= static_cast<int>(sizeof(packet.line)) &&
      xQueueReceive(fromPhones, &packet, 0) == pdTRUE) {
    Serial.write(reinterpret_cast<const uint8_t*>(packet.line), packet.length);
  }
}

}  // namespace gabay_ble
