#if LAKBAY_DISPLAY_TFT

#include "oled_ui.h"

#include <Arduino.h>
#include <TFT_eSPI.h>
#include <atomic>
#include <cstring>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "gabay_logo_tft.h"
#if LAKBAY_PRESENTATION_FIRMWARE
#include "oled_transport.h"
#endif

namespace oled {
namespace {

constexpr int Width = 480;
constexpr int Height = 320;
constexpr int HeaderHeight = 62;
constexpr int FooterTop = 267;
constexpr int FieldWidth = 296;
constexpr int FieldHeight = 48;
constexpr int64_t SecondUs = 1000000;
constexpr const char* StopName[] = {"Fuente Osmena Circle", "JY Square / Lahug"};
constexpr const char* StopShortName[] = {"Fuente Osmena", "JY Square Lahug"};

constexpr uint16_t rgb(uint8_t red, uint8_t green, uint8_t blue) {
  return ((red & 0xF8) << 8) | ((green & 0xFC) << 3) | (blue >> 3);
}

constexpr uint16_t Page = rgb(7, 21, 13);
constexpr uint16_t Surface = rgb(16, 37, 23);
constexpr uint16_t Header = rgb(12, 42, 25);
constexpr uint16_t Selected = rgb(24, 59, 34);
constexpr uint16_t Border = rgb(48, 90, 59);
constexpr uint16_t Ink = rgb(236, 250, 237);
constexpr uint16_t Muted = rgb(166, 194, 174);
constexpr uint16_t Green = rgb(77, 224, 121);

struct Request {
  Scene scene;
  uint32_t resync = 0;
#if LAKBAY_PRESENTATION_FIRMWARE
  OledFrame hostFrame{};
  bool hostMode = false;
#endif
};

TFT_eSPI lcd;
TFT_eSprite field(&lcd);
bool fieldBuffered = false;
QueueHandle_t sceneQueue = nullptr;
Request request;  // The Arduino loop is the sole producer.
const char* firmwareLabel = "";
const char* networkLabel = "";
std::atomic<bool> panelReady{false};
portMUX_TYPE metricsLock = portMUX_INITIALIZER_UNLOCKED;
Stats metrics;
int64_t recentFrames[32]{};
unsigned nextFrame = 0;

void text(TFT_eSPI& target, int x, int y, const char* value, uint8_t size,
          uint16_t color, uint8_t datum = TL_DATUM) {
  target.setTextColor(color);
  target.setTextSize(size);
  target.setTextDatum(datum);
  target.drawString(value, x, y, 1);
}

// Compose changing digits before sending the region so previous digits do not
// flash blank between clears and redraws. The full display has no framebuffer.
void valueField(int x, int y, int width, int height, const char* value,
                uint8_t size, uint16_t color, uint16_t background = Surface,
                bool rightAligned = false) {
  const auto datum = rightAligned ? TR_DATUM : TL_DATUM;
  const int localX = rightAligned ? width : 0;
  if (fieldBuffered) {
    field.fillRect(0, 0, width, height, background);
    text(field, localX, (height - 8 * size) / 2, value, size, color, datum);
    field.pushSprite(x, y, 0, 0, width, height);
  } else {
    lcd.fillRect(x, y, width, height, background);
    text(lcd, x + localX, y + (height - 8 * size) / 2, value, size, color, datum);
  }
}

void countText(char (&out)[5], int count) {
  if (count > 999) std::strcpy(out, "999+");
  else snprintf(out, sizeof(out), "%d", count > 0 ? count : 0);
}

void distanceText(char (&out)[12], const Stop& stop, bool detail = false) {
  const int cm = stop.distanceCm;
  if (cm <= 0) snprintf(out, sizeof(out), "%s", stop.tally > 0 ? "Scanning" : "Idle");
  else if (cm < 100 || (detail && cm < 100000)) snprintf(out, sizeof(out), "%d cm", cm);
  else if (cm < 1000) snprintf(out, sizeof(out), "%d.%d m", cm / 100, (cm / 10) % 10);
  else if (cm < 100000) snprintf(out, sizeof(out), "%d m", cm / 100);
  else std::strcpy(out, "1 km+");
}

void card(int x, int y, int width, int height) {
  lcd.fillRoundRect(x, y, width, height, 10, Surface);
  lcd.drawRoundRect(x, y, width, height, 10, Border);
}

void header(const char* title) {
  lcd.fillRect(0, 0, Width, HeaderHeight, Header);
  lcd.drawFastHLine(0, HeaderHeight - 1, Width, Border);
  text(lcd, 18, 8, "Gabay", 4, Green);
  text(lcd, 19, 42, "17B  Colon - Lahug", 2, Muted);
  text(lcd, 460, 12, title, 2, Ink, TR_DATUM);
}

void webStatus(bool connected) {
  valueField(293, 34, 167, 24, connected ? "Web online" : "Standalone", 2,
             connected ? Green : Muted, Header, true);
}

void navFooter(View view, const char* hint = "Tap PASS / DROP to change page") {
  lcd.drawFastHLine(0, FooterTop, Width, Border);
  text(lcd, 18, 288, hint, 2, Muted);
  char page[10];
  snprintf(page, sizeof(page), "%u / %u", view + 1U, static_cast<unsigned>(PAGE_COUNT));
  text(lcd, 460, 288, page, 2, Green, TR_DATUM);
}

void splash() {
  lcd.fillScreen(tft_logo::Background);
  lcd.setSwapBytes(true);
  const int logoY = (Height - tft_logo::Height - 52) / 2;
  lcd.pushImage((Width - tft_logo::Width) / 2, logoY,
                tft_logo::Width, tft_logo::Height, tft_logo::Pixels);
  lcd.setSwapBytes(false);
  text(lcd, Width / 2, logoY + tft_logo::Height + 12, "Gabay", 5, Green, TC_DATUM);
}

void overview(const Scene& scene, const Scene& before, bool full) {
  if (full) header("Route overview");
  for (int index = 0; index < 2; ++index) {
    const int x = 16 + 232 * index;
    const Stop& stop = scene.stops[index];
    const Stop& old = before.stops[index];
    if (full) {
      card(x, 79, 216, 166);
      text(lcd, x + 13, 95, StopShortName[index], 2, Ink);
    }
    if (full || stop.distanceCm != old.distanceCm ||
        (stop.distanceCm <= 0 && (stop.tally > 0) != (old.tally > 0))) {
      char distance[12];
      distanceText(distance, stop);
      const bool ranging = stop.distanceCm > 0;
      valueField(x + 13, 122, 190, 42, distance, ranging ? 5 : 3, ranging ? Green : Muted);
    }
    if (full || stop.tally != old.tally) {
      char count[5];
      char waiting[16];
      countText(count, stop.tally);
      snprintf(waiting, sizeof(waiting), "%s riders", count);
      valueField(x + 13, 193, 190, 24, waiting, 2, Muted);
    }
  }
  if (full) {
    navFooter(scene.view, "Hold PASS / DROP for menu");
    text(lcd, 18, 246, "Onboard", 2, Muted);
  }
  if (full || scene.totalPassengers != before.totalPassengers) {
    char count[5];
    countText(count, scene.totalPassengers);
    valueField(117, 244, 58, 22, count, 2, Green, Page);
  }
}

void stopDetail(const Scene& scene, const Scene& before, int index, bool full) {
  const Stop& stop = scene.stops[index];
  const Stop& old = before.stops[index];
  if (full) {
    header(index == 0 ? "Stop 1" : "Stop 2");
    text(lcd, 18, 78, StopName[index], 3, Ink);
    card(16, 113, 308, 134);
    card(336, 113, 128, 134);
    text(lcd, 350, 127, "Riders", 2, Muted);
    navFooter(scene.view);
  }
  if (full || stop.distanceCm != old.distanceCm ||
      (stop.distanceCm <= 0 && (stop.tally > 0) != (old.tally > 0))) {
    char distance[12];
    distanceText(distance, stop, true);
    const bool ranging = stop.distanceCm > 0;
    const uint8_t size = ranging ? (std::strlen(distance) > 7 ? 5 : 6) : 4;
    valueField(29, 128, 282, 48, distance, size, ranging ? Green : Muted);
  }
  if (full || stop.rssi != old.rssi || stop.zone != old.zone ||
      (stop.distanceCm > 0) != (old.distanceCm > 0) || (stop.tally > 0) != (old.tally > 0)) {
    char signal[24];
    if (stop.distanceCm > 0) snprintf(signal, sizeof(signal), "RSSI %d dBm", stop.rssi);
    else std::strcpy(signal, stop.tally > 0 ? "Ranging..." : "No riders");
    valueField(29, 182, 282, 24, signal, 2, Muted);
    valueField(29, 211, 282, 24, stop.zone ? stop.zone : "", 2, Green);
  }
  if (full || stop.tally != old.tally) {
    char count[5];
    countText(count, stop.tally);
    valueField(350, 164, 100, 48, count, 4, Ink);
  }
}

void driver(const Scene& scene, const Scene& before, bool full) {
  if (full) {
    header("Driver");
    card(16, 79, 216, 166);
    card(248, 79, 216, 166);
    text(lcd, 29, 95, "Onboard", 2, Muted);
    text(lcd, 261, 95, "Exited this trip", 2, Muted);
    navFooter(scene.view);
  }
  char count[5];
  if (full || scene.totalPassengers != before.totalPassengers) {
    countText(count, scene.totalPassengers);
    valueField(29, 137, 190, 48, count, 6, Green);
  }
  if (full || scene.trips != before.trips) {
    countText(count, scene.trips);
    valueField(261, 137, 190, 48, count, 6, Green);
  }
}

void diagnostics(const Scene& scene, const Scene& before, bool full) {
  if (full) {
    header("Diagnostics");
    card(16, 78, 448, 170);
    text(lcd, 31, 94, "Display", 2, Ink);
    text(lcd, 449, 94, "ILI9488 / SPI", 2, Muted, TR_DATUM);
    text(lcd, 31, 131, "UWB radio", 2, Ink);
    text(lcd, 31, 168, "Buzzer", 2, Ink);
    text(lcd, 31, 205, "PASS / DROP", 2, Ink);
    navFooter(scene.view);
  }
  if (full || scene.uwbReady != before.uwbReady) {
    valueField(277, 127, 172, 24, scene.uwbReady ? "Ready" : "Offline", 2,
               scene.uwbReady ? Green : Muted, Surface, true);
  }
  if (full || scene.beepOn != before.beepOn) {
    valueField(277, 164, 172, 24, scene.beepOn ? "Active" : "Idle", 2,
               scene.beepOn ? Green : Muted, Surface, true);
  }
  if (full || scene.passPressed != before.passPressed || scene.dropPressed != before.dropPressed) {
    char buttons[25];
    snprintf(buttons, sizeof(buttons), "%s / %s",
             scene.passPressed ? "Down" : "Up", scene.dropPressed ? "Down" : "Up");
    valueField(277, 201, 172, 24, buttons, 2,
               scene.passPressed || scene.dropPressed ? Green : Muted, Surface, true);
  }
}

void systemInfo(const Scene& scene, const Scene& before, bool full) {
  if (full) {
    header("System");
    card(16, 78, 448, 170);
    text(lcd, 31, 94, "Firmware", 2, Ink);
    text(lcd, 449, 94, firmwareLabel, 2, Muted, TR_DATUM);
    text(lcd, 31, 131, "Uptime", 2, Ink);
    text(lcd, 31, 168, "Network", 2, Ink);
    text(lcd, 449, 168, networkLabel, 2, Muted, TR_DATUM);
    text(lcd, 31, 205, "Free RAM", 2, Ink);
    navFooter(scene.view);
  }
  if (full || scene.uptime != before.uptime) {
    char uptime[22];
    const unsigned long seconds = scene.uptime;
    snprintf(uptime, sizeof(uptime), "%02lu:%02lu:%02lu", seconds / 3600,
             (seconds % 3600) / 60, seconds % 60);
    valueField(277, 127, 172, 24, uptime, 2, Muted, Surface, true);
  }
  if (full || scene.freeHeap != before.freeHeap) {
    char heap[19];
    snprintf(heap, sizeof(heap), "%lu B", static_cast<unsigned long>(scene.freeHeap));
    valueField(277, 201, 172, 24, heap, 2, Muted, Surface, true);
  }
}

void picker(const Scene& scene, const Scene& before, bool full) {
  const bool dropping = scene.view == VIEW_DROP_OFF;
  if (full) {
    header(dropping ? "Drop off" : "Passenger");
    text(lcd, 18, 73, "Select a stop", 2, Muted);
  }
  for (int index = 0; index < 2; ++index) {
    const bool selected = scene.selectedStop == index;
    if (!full && selected == (before.selectedStop == index) &&
        scene.stops[index].tally == before.stops[index].tally) continue;
    const int y = 103 + 78 * index;
    lcd.fillRoundRect(16, y, 448, 62, 10, selected ? Selected : Surface);
    lcd.drawRoundRect(16, y, 448, 62, 10, selected ? Green : Border);
    text(lcd, 31, y + 23, index == 0 ? "PASS" : "DROP", 2, selected ? Green : Muted);
    text(lcd, 105, y + 23, StopName[index], 2, Ink);
    if (dropping) {
      char count[5];
      countText(count, scene.stops[index].tally);
      text(lcd, 445, y + 22, count, 2, Ink, TR_DATUM);
    }
  }
  const bool empty = dropping && scene.stops[scene.selectedStop].tally <= 0;
  const bool wasEmpty = dropping && before.stops[before.selectedStop].tally <= 0;
  if (full || empty != wasEmpty) {
    lcd.fillRect(0, FooterTop, Width, Height - FooterTop, empty ? Page : Header);
    lcd.drawFastHLine(0, FooterTop, Width, Border);
    text(lcd, 18, 285, empty ? "No riders here. Hold DROP to cancel."
                              : "Hold PASS to confirm / DROP to cancel", 2, Ink);
  }
}

void arrival(const Scene& scene, const Scene& before, int index, bool full) {
  const Stop& stop = scene.stops[index];
  const Stop& old = before.stops[index];
  if (full) {
    header("In range");
    card(16, 79, 448, 166);
    text(lcd, 31, 95, StopName[index], 3, Ink);
    text(lcd, 449, 137, "Riders for this stop", 2, Muted, TR_DATUM);
    lcd.fillRect(0, FooterTop, Width, Height - FooterTop, Selected);
    lcd.fillRect(0, FooterTop, Width, 2, Green);
    text(lcd, Width / 2, 283, "EXIT WHEN STOPPED", 3, Green, TC_DATUM);
  }
  if (full || stop.distanceCm != old.distanceCm) {
    char distance[12];
    distanceText(distance, stop);
    const bool ranging = stop.distanceCm > 0;
    valueField(31, 156, 183, 48, distance, ranging ? 6 : 3, ranging ? Green : Muted);
  }
  if (full || stop.tally != old.tally) {
    char count[5];
    countText(count, stop.tally);
    valueField(301, 157, 148, 48, count, 6, Ink, Surface, true);
  }
}

void renderScene(const Scene& scene, const Scene& before, bool force) {
  const bool full = force || scene.view != before.view;
  if (scene.view == VIEW_SPLASH) {
    splash();
    return;
  }

  lcd.startWrite();
  if (full) lcd.fillRect(0, HeaderHeight, Width, Height - HeaderHeight, Page);
  switch (scene.view) {
    case PAGE_OVERVIEW: overview(scene, before, full); break;
    case PAGE_BEACON1: stopDetail(scene, before, 0, full); break;
    case PAGE_BEACON2: stopDetail(scene, before, 1, full); break;
    case PAGE_DRIVER: driver(scene, before, full); break;
    case PAGE_DIAGNOSTICS: diagnostics(scene, before, full); break;
    case PAGE_SYSTEM: systemInfo(scene, before, full); break;
    case VIEW_PASSENGER:
    case VIEW_DROP_OFF: picker(scene, before, full); break;
    case VIEW_ARRIVAL_B1: arrival(scene, before, 0, full); break;
    case VIEW_ARRIVAL_B2: arrival(scene, before, 1, full); break;
    case VIEW_SPLASH: break;
  }
  if (full || scene.phoneConnected != before.phoneConnected) webStatus(scene.phoneConnected);
  lcd.endWrite();
}

#if LAKBAY_PRESENTATION_FIRMWARE
bool renderHost(const OledFrame& frame, const OledFrame& before, bool force) {
  constexpr int Scale = 3;
  constexpr int ImageWidth = OLED_WIDTH * Scale;
  constexpr int Left = (Width - ImageWidth) / 2;
  constexpr int Top = (Height - OLED_HEIGHT * Scale) / 2;
  uint16_t line[ImageWidth];
  bool drew = false;
  if (force) lcd.fillScreen(TFT_BLACK);
  lcd.setSwapBytes(true);
  lcd.startWrite();
  for (unsigned page = 0; page < OLED_ROWS; ++page) {
    const uint8_t* pixels = frame.pixels + page * OLED_WIDTH;
    if (!force && std::memcmp(pixels, before.pixels + page * OLED_WIDTH, OLED_WIDTH) == 0) continue;
    lcd.setAddrWindow(Left, Top + page * 8 * Scale, ImageWidth, 8 * Scale);
    for (int row = 0; row < 8; ++row) {
      for (unsigned x = 0; x < OLED_WIDTH; ++x) {
        const uint16_t color = pixels[x] & (1U << row) ? TFT_WHITE : TFT_BLACK;
        for (int copy = 0; copy < Scale; ++copy) line[x * Scale + copy] = color;
      }
      for (int copy = 0; copy < Scale; ++copy) lcd.pushPixels(line, ImageWidth);
    }
    drew = true;
  }
  lcd.endWrite();
  lcd.setSwapBytes(false);
  return drew;
}
#endif

void recordFrame(int64_t start, bool resynced = false) {
  const int64_t end = esp_timer_get_time();
  const uint32_t duration = end - start;
  const uint32_t freeStack = uxTaskGetStackHighWaterMark(nullptr);
  portENTER_CRITICAL(&metricsLock);
  metrics.renderUs = duration;
  if (duration > metrics.renderPeakUs) metrics.renderPeakUs = duration;
  metrics.stackFreeBytes = freeStack;
  ++metrics.framesPresented;
  if (resynced) ++metrics.maintenanceRefreshes;
  recentFrames[nextFrame] = end;
  nextFrame = (nextFrame + 1) % 32;
  portEXIT_CRITICAL(&metricsLock);
}

void initPanel() {
  lcd.init();
  lcd.setRotation(1);
  lcd.setTextWrap(false, false);
}

void run(void*) {
  Request incoming;
  xQueueReceive(sceneQueue, &incoming, portMAX_DELAY);
  initPanel();
  fieldBuffered = field.createSprite(FieldWidth, FieldHeight) != nullptr;
  field.setTextWrap(false, false);

  const int64_t splashStart = esp_timer_get_time();
  splash();
  recordFrame(splashStart);
  panelReady.store(true);
  vTaskDelay(pdMS_TO_TICKS(2000));
  xQueueReceive(sceneQueue, &incoming, 0);

  Scene previous;
  uint32_t resync = 0;
#if LAKBAY_PRESENTATION_FIRMWARE
  OledFrame previousHost{};
  bool hadHost = false;
#endif
  for (;;) {
    const int64_t start = esp_timer_get_time();
    const bool resynced = incoming.resync != resync;
    // The LCD can lose its separate supply while the ESP32 keeps running.
    if (resynced) initPanel();
#if LAKBAY_PRESENTATION_FIRMWARE
    if (incoming.hostMode) {
      const bool force = resynced || !hadHost;
      if (renderHost(incoming.hostFrame, previousHost, force)) recordFrame(start, resynced);
      previousHost = incoming.hostFrame;
      hadHost = true;
    } else
#endif
    if (resynced || !(incoming.scene == previous)) {
      renderScene(incoming.scene, previous, resynced);
      previous = incoming.scene;
      recordFrame(start, resynced);
    }
    resync = incoming.resync;
    xQueueReceive(sceneQueue, &incoming, portMAX_DELAY);
  }
}

}  // namespace

void begin(int, int, const char* firmwareVersion, const char* networkId) {
  sceneQueue = xQueueCreate(1, sizeof(Request));
  if (!sceneQueue) return;
  firmwareLabel = firmwareVersion;
  networkLabel = networkId;
  metrics.clockHz = SPI_FREQUENCY;
  if (xTaskCreatePinnedToCore(run, "tft", 6144, nullptr, 1, nullptr, 0) != pdPASS) {
    vQueueDelete(sceneQueue);
    sceneQueue = nullptr;
    return;
  }
  xQueueOverwrite(sceneQueue, &request);
}

void submit(const Scene& scene) {
  if (!sceneQueue || request.scene == scene) return;
#if LAKBAY_PRESENTATION_FIRMWARE
  if (request.hostMode) return;
#endif
  request.scene = scene;
  xQueueOverwrite(sceneQueue, &request);
}

#if LAKBAY_PRESENTATION_FIRMWARE
bool submitHostFrame(const OledFrame& frame, bool) {
  if (!sceneQueue) return false;
  request.hostMode = true;
  request.hostFrame = frame;
  return xQueueOverwrite(sceneQueue, &request) == pdPASS;
}
#endif

void requestResync() {
  if (!sceneQueue) return;
  ++request.resync;
  xQueueOverwrite(sceneQueue, &request);
}

uint8_t address() { return 0; }

bool ready() { return panelReady.load(); }

Stats stats() {
  const int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&metricsLock);
  Stats result = metrics;
  for (int64_t frame : recentFrames) {
    if (frame > 0 && now - frame < SecondUs) ++result.fps;
  }
  portEXIT_CRITICAL(&metricsLock);
  return result;
}

const char* controller() { return "ILI9488"; }

}  // namespace oled

#endif
