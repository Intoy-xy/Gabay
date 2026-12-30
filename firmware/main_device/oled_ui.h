#pragma once

#include <cstdint>

#if LAKBAY_PRESENTATION_FIRMWARE
struct OledFrame;
#endif

namespace oled {

enum View : uint8_t {
  PAGE_OVERVIEW, PAGE_BEACON1, PAGE_BEACON2, PAGE_DRIVER, PAGE_DIAGNOSTICS, PAGE_SYSTEM,
  PAGE_COUNT, VIEW_PASSENGER = PAGE_COUNT, VIEW_DROP_OFF, VIEW_ARRIVAL_B1, VIEW_ARRIVAL_B2,
  VIEW_SPLASH,
};

struct Stop {
  int distanceCm = 0;
  int tally = 0;
  int rssi = 0;
  const char* zone = nullptr;

  bool operator==(const Stop& other) const {
    return distanceCm == other.distanceCm && tally == other.tally &&
           rssi == other.rssi && zone == other.zone;
  }
};

// Only data visible on the requested page is published by the main loop.
struct Scene {
  View view = VIEW_SPLASH;
  bool phoneConnected = false;
  uint8_t selectedStop = 0;
  Stop stops[2];
  int totalPassengers = 0;
  int trips = 0;
  bool uwbReady = false;
  bool beepOn = false;
  bool passPressed = false;
  bool dropPressed = false;
  uint8_t address = 0;
  uint32_t uptime = 0;
  uint32_t freeHeap = 0;

  bool operator==(const Scene& other) const {
    return view == other.view && phoneConnected == other.phoneConnected &&
           selectedStop == other.selectedStop && stops[0] == other.stops[0] &&
           stops[1] == other.stops[1] && totalPassengers == other.totalPassengers &&
           trips == other.trips && uwbReady == other.uwbReady && beepOn == other.beepOn &&
           passPressed == other.passPressed && dropPressed == other.dropPressed &&
           address == other.address && uptime == other.uptime && freeHeap == other.freeHeap;
  }
};

struct Stats {
  uint32_t address = 0;
  uint32_t clockHz = 0;
  uint32_t writeErrors = 0;
  uint32_t lastWireError = 0;
  uint32_t failedBusLines = 0xFF;
  uint32_t maintenanceRefreshes = 0;
  uint32_t framesPresented = 0;
  uint32_t framesDropped = 0;
  uint32_t frameSpikes = 0;
  uint32_t fps = 0;
  uint32_t animationFpsX10 = 0;
  uint32_t renderUs = 0;
  uint32_t renderPeakUs = 0;
  uint32_t transferUs = 0;
  uint32_t transferPeakUs = 0;
  uint32_t transferBytes = 0;
  uint32_t stackFreeBytes = 0;
};

void begin(int sda, int scl, const char* firmwareVersion, const char* networkId);
void submit(const Scene& scene);
#if LAKBAY_PRESENTATION_FIRMWARE
bool submitHostFrame(const OledFrame& frame, bool full);
#endif
void requestResync();
bool ready();
uint8_t address();
Stats stats();
const char* controller();

}  // namespace oled
