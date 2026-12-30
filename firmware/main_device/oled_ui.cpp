#include "oled_ui.h"

#include <Arduino.h>
#include <Adafruit_SSD1306.h>
#include <Wire.h>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include "gabay_logo.h"
#include "oled_animation.h"
#include "oled_transport.h"

namespace oled {
namespace {

constexpr int SCREEN_WIDTH = OLED_WIDTH;
constexpr int64_t ONE_SECOND_US = 1000000;
constexpr int64_t BOOT_SPLASH_US = 2 * ONE_SECOND_US;
constexpr int64_t FRAME_SPIKE_US = 6000;
constexpr int PICKER_MARKER_Y[] = {19, 37};
constexpr const char* STOP_NAME[] = {"Fuente Osmena Circle", "JY Square / Lahug"};
constexpr const char* STOP_SHORT_NAME[] = {"FUENTE", "LAHUG"};

class DrawingBuffer : public Adafruit_SSD1306 {
public:
  DrawingBuffer() : Adafruit_SSD1306(OLED_WIDTH, OLED_HEIGHT, &Wire, -1) {}

  bool allocate() {
    buffer = static_cast<uint8_t*>(std::calloc(OLED_FRAME_BYTES, 1));
    setTextWrap(false);
    return buffer != nullptr;
  }

  void release() {
    std::free(buffer);
    buffer = nullptr;
  }
};

class Renderer {
public:
  DrawingBuffer display;
  OledFrame frame{};
  const char* firmwareVersion = "";
  const char* networkId = "";

  bool setScene(const Scene& next, int64_t now, bool connected, bool fastBus);
  void compose(int64_t now, bool connected, bool fastBus);
  bool animating() const { return motion != Motion::None; }

private:
  enum class Motion { None, Page, Picker };
  Scene scene;
  bool repaint = true;
  Motion motion = Motion::None;
  OledTween position;

  void shiftBody(int offset, const uint8_t* source);
  void drawMarker(int top);
  void drawScene();
  void drawText(int16_t x, int16_t y, const char* text, uint8_t size = 1,
                uint16_t color = SSD1306_WHITE);
  void drawTextRight(int16_t right, int16_t y, const char* text, uint8_t size = 1);
  void drawHeader(const char* title);
  void drawFooterNav(const char* hint);
  void drawCountCard(int16_t x, const char* name, int count, const char* status);
  void drawStopCard(int16_t x, int index);
  void drawBootSplash();
  void drawStopOption(int16_t y, int stop, const char* name, bool showCount);
  void drawPageOverview();
  void drawPageBeaconDetail(int index);
  void drawPageDriver();
  void drawButtonStatus(int16_t x, const char* label, bool pressed);
  void drawPageDiagnostics();
  void drawPageSystem();
  void drawArrivalScreen(int index);
};

bool Renderer::setScene(const Scene& next, int64_t now, bool connected, bool fastBus) {
  const bool changedView = next.view != scene.view;
  const bool picker = next.view == VIEW_PASSENGER || next.view == VIEW_DROP_OFF;
  const bool changedSelection = !changedView && picker && next.selectedStop != scene.selectedStop;
  if (changedView) {
    motion = Motion::None;
    if (connected && fastBus && next.view < PAGE_COUNT && scene.view < PAGE_COUNT) {
      const int step = (next.view - scene.view + PAGE_COUNT) % PAGE_COUNT;
      const float offset = step <= PAGE_COUNT / 2 ? 16.0f : -16.0f;
      position.start(offset, 0.0f, now, 150000, OledEase::Out);
      motion = Motion::Page;
    }
  } else if (changedSelection && connected) {
    const float from = motion == Motion::Picker ? position.valueAt(now) : PICKER_MARKER_Y[scene.selectedStop];
    position.start(from, PICKER_MARKER_Y[next.selectedStop], now, 150000, OledEase::InOut);
    motion = Motion::Picker;
  }

  Scene previous = scene;
  // Keep the menu bitmap when moving only its marker. Drop Off's footer also
  // depends on whether the currently selected stop has a rider to remove.
  if (!changedSelection || next.view != VIEW_DROP_OFF ||
      (next.stops[scene.selectedStop].tally <= 0) == (next.stops[next.selectedStop].tally <= 0)) {
    previous.selectedStop = next.selectedStop;
  }
  repaint = repaint || !(previous == next);
  scene = next;
  return changedView || changedSelection;
}

void Renderer::compose(int64_t now, bool connected, bool fastBus) {
  if (!connected || (motion == Motion::Page && !fastBus) || !position.activeAt(now)) {
    motion = Motion::None;
  }
  if (repaint) {
    drawScene();
    repaint = false;
  }
  const uint8_t* source = display.getBuffer();
  std::memcpy(frame.pixels, source, OLED_FRAME_BYTES);
  if (motion == Motion::Page) {
    const int offset = static_cast<int>(std::lround(position.valueAt(now)));
    if (offset != 0) shiftBody(offset, source);
  } else if (scene.view == VIEW_PASSENGER || scene.view == VIEW_DROP_OFF) {
    const float y = motion == Motion::Picker ? position.valueAt(now) : PICKER_MARKER_Y[scene.selectedStop];
    drawMarker(static_cast<int>(std::lround(y)));
  }
}

void Renderer::shiftBody(int offset, const uint8_t* source) {
  // Y=14..51 moves while the header, footer and their rules stay anchored.
  for (int page = 1; page <= 6; ++page) {
    const uint8_t mask = page == 1 ? 0xC0 : page == 6 ? 0x0F : 0xFF;
    const int base = page * OLED_WIDTH;
    for (int x = 0; x < OLED_WIDTH; ++x) {
      const int from = x - offset;
      const uint8_t moved = from >= 0 && from < OLED_WIDTH ? source[base + from] : 0;
      frame.pixels[base + x] = (source[base + x] & ~mask) | (moved & mask);
    }
  }
}

void Renderer::drawMarker(int top) {
  for (int y = top; y < top + 8; ++y) {
    uint8_t* row = frame.pixels + (y / 8) * OLED_WIDTH;
    const uint8_t bit = 1U << (y % 8);
    row[3] |= bit;
    if (y != top && y != top + 7) {
      row[2] |= bit;
      row[4] |= bit;
    }
  }
}

struct Request {
  Scene scene;
  uint32_t resync = 0;
#if LAKBAY_PRESENTATION_FIRMWARE
  OledFrame hostFrame{};
  uint32_t fullFrames = 0;
  bool hostMode = false;
#endif
};

struct Metrics {
  Stats data;
  int64_t recentFrames[32]{};
  uint8_t nextSample = 0;
  int64_t firstAnimationFrame = 0;
  uint32_t animationFrames = 0;
  int64_t stackSampleAt = 0;

  void beginAnimation() {
    firstAnimationFrame = 0;
    animationFrames = 0;
  }
};

QueueHandle_t sceneQueue = nullptr;
Request request;  // Only the Arduino loop publishes requests.
Renderer renderer;
Metrics metrics;
portMUX_TYPE metricsLock = portMUX_INITIALIZER_UNLOCKED;
std::atomic<uint8_t> panelAddress{0};
int pinSda;
int pinScl;

void recordFrame(OledTransport& panel, OledPresent result, int64_t finished,
                 uint32_t renderUs, uint32_t transferUs, bool rendered,
                 bool animated, uint32_t missed, bool spike) {
  uint32_t stackFree = 0;
  const bool sampledStack = finished >= metrics.stackSampleAt;
  if (sampledStack) {
    stackFree = uxTaskGetStackHighWaterMark(nullptr);
    metrics.stackSampleAt = finished + ONE_SECOND_US;
  }
  panelAddress.store(panel.address());
  portENTER_CRITICAL(&metricsLock);
  Stats& data = metrics.data;
  data.address = panel.address();
  data.clockHz = panel.clock();
  data.writeErrors = panel.failures();
  data.lastWireError = panel.lastWireError();
  data.failedBusLines = panel.failedBusLines();
  data.maintenanceRefreshes = panel.refreshes();
  data.framesDropped += missed + (animated && result == OledPresent::Failed ? 1 : 0);
  if (spike) ++data.frameSpikes;
  if (sampledStack) data.stackFreeBytes = stackFree;
  if (rendered) {
    data.renderUs = renderUs;
    if (renderUs > data.renderPeakUs) data.renderPeakUs = renderUs;
  }
  if (result != OledPresent::Idle) {
    data.transferUs = transferUs;
    data.transferBytes = panel.lastDataBytes();
    if (transferUs > data.transferPeakUs) data.transferPeakUs = transferUs;
  }
  if (result == OledPresent::Updated) {
    ++data.framesPresented;
    metrics.recentFrames[metrics.nextSample] = finished;
    metrics.nextSample = (metrics.nextSample + 1) % 32;
    if (animated) {
      if (metrics.animationFrames++ == 0) {
        metrics.firstAnimationFrame = finished;
      } else {
        const int64_t elapsed = finished - metrics.firstAnimationFrame;
        if (elapsed > 0) {
          data.animationFpsX10 = (metrics.animationFrames - 1) * 10 * ONE_SECOND_US / elapsed;
        }
      }
    }
  }
  portEXIT_CRITICAL(&metricsLock);
}

void run(void*) {
  OledTransport panel(Wire, pinSda, pinScl);
  Request incoming;
  xQueueReceive(sceneQueue, &incoming, portMAX_DELAY);
  int64_t frameAt = esp_timer_get_time();
  // Give the panel time to connect. After this window, a late panel opens on the live scene.
  int64_t splashUntil = frameAt + BOOT_SPLASH_US;
  bool splashShown = false;
  bool splashActive = true;
  uint32_t resync = 0;
  bool newRequest = true;
  bool pending = true;
#if LAKBAY_PRESENTATION_FIRMWARE
  uint32_t shownFullFrames = 0;
#endif

  for (;;) {
    const int64_t now = esp_timer_get_time();
    const bool endSplash = splashActive && now >= splashUntil;
    if (endSplash) {
      splashActive = false;
      frameAt = now;
    }
    const bool connected = panel.address() != 0;
    const bool fastBus = panel.clock() == 400000;
#if LAKBAY_PRESENTATION_FIRMWARE
    const bool hostMode = !splashActive && incoming.hostMode;
#else
    constexpr bool hostMode = false;
#endif
    if (newRequest || endSplash) {
      if (!splashActive) {
        pending = true;
        if (hostMode) {
          frameAt = now;
        } else if (renderer.setScene(incoming.scene, now, connected, fastBus)) {
          frameAt = now;
          if (renderer.animating()) metrics.beginAnimation();
        }
      }
      if (resync != incoming.resync) {
        resync = incoming.resync;
        panel.requestResync();
        frameAt = now;
      }
    }

    const bool animated = !hostMode && renderer.animating();
    const bool maintenance = panel.maintenanceInMs(millis(), animated) == 0;
    const bool render = (pending || animated) && (connected ? now >= frameAt : maintenance);
    if (render || maintenance) {
      uint32_t missed = 0;
      const bool sampledAnimation = connected && animated && render;
      const bool late = sampledAnimation && now - frameAt >= FRAME_SPIKE_US;
      const int64_t renderStart = esp_timer_get_time();
      if (render) {
        if (!hostMode) renderer.compose(now, connected, fastBus);
        if (sampledAnimation) missed = advanceOledFrameDeadline(frameAt, now);
        else frameAt = now + OLED_FRAME_PERIOD_US;
        pending = false;
      }
      const int64_t transferStart = esp_timer_get_time();
#if LAKBAY_PRESENTATION_FIRMWARE
      const auto result = hostMode
          ? panel.present(incoming.hostFrame, millis(), false, endSplash || incoming.fullFrames != shownFullFrames)
          : panel.present(renderer.frame, millis(), renderer.animating(), endSplash);
      if (hostMode) shownFullFrames = incoming.fullFrames;
#else
      const auto result = panel.present(renderer.frame, millis(), renderer.animating(), endSplash);
#endif
      const int64_t finished = esp_timer_get_time();
      if (splashActive && !splashShown && result == OledPresent::Updated) {
        splashShown = true;
        splashUntil = finished + BOOT_SPLASH_US;
      }
      recordFrame(panel, result, finished, hostMode ? 0 : transferStart - renderStart,
                  finished - transferStart,
                  render, sampledAnimation, missed,
                  late || (render && finished - now > OLED_FRAME_PERIOD_US));
    }

    const bool nextAnimation = !hostMode && renderer.animating();
    uint32_t waitMs = panel.maintenanceInMs(millis(), nextAnimation);
    if (panel.address() && (pending || nextAnimation)) {
      const int64_t untilFrame = frameAt - esp_timer_get_time();
      const uint32_t frameWait = untilFrame > 0 ? (untilFrame + 999) / 1000 : 0;
      if (frameWait < waitMs) waitMs = frameWait;
    }
    if (splashActive) {
      const int64_t untilSplash = splashUntil - esp_timer_get_time();
      const uint32_t splashWait = untilSplash > 0 ? (untilSplash + 999) / 1000 : 0;
      if (splashWait < waitMs) waitMs = splashWait;
    }
    newRequest = xQueueReceive(sceneQueue, &incoming, pdMS_TO_TICKS(waitMs)) == pdPASS;
  }
}

void Renderer::drawText(int16_t x, int16_t y, const char* text, uint8_t size,
                        uint16_t color) {
  display.setTextSize(size);
  display.setTextColor(color);
  display.setCursor(x, y);
  display.print(text);
}

void Renderer::drawTextRight(int16_t right, int16_t y, const char* text, uint8_t size) {
  const int16_t width = static_cast<int16_t>(std::strlen(text) * 6 * size);
  drawText(right - width, y, text, size);
}

void Renderer::drawHeader(const char* title) {
  display.fillRoundRect(0, 0, 23, 11, 2, SSD1306_WHITE);
  drawText(3, 2, "17B", 1, SSD1306_BLACK);
  drawText(28, 2, title);
  display.drawCircle(105, 5, 2, SSD1306_WHITE);
  if (scene.phoneConnected) display.fillCircle(105, 5, 2, SSD1306_WHITE);
  drawText(110, 2, "WEB");
  display.drawFastHLine(0, 12, SCREEN_WIDTH, SSD1306_WHITE);
}

void Renderer::drawFooterNav(const char* hint) {
  char nav[12];
  snprintf(nav, sizeof(nav), "< %d/%d >", scene.view + 1, PAGE_COUNT);
  display.drawFastHLine(0, 53, SCREEN_WIDTH, SSD1306_WHITE);
  drawText(2, 56, hint);
  drawTextRight(126, 56, nav);
}

void formatCount(char* out, size_t size, int count) {
  if (count > 999) {
    snprintf(out, size, "999+");
  } else {
    snprintf(out, size, "%d", count > 0 ? count : 0);
  }
}

void formatDistance(char* out, size_t size, int cm) {
  if (cm < 100) {
    snprintf(out, size, "%dcm", cm);
  } else if (cm < 1000) {
    snprintf(out, size, "%d.%dm", cm / 100, (cm / 10) % 10);
  } else if (cm < 100000) {
    snprintf(out, size, "%dm", cm / 100);
  } else {
    snprintf(out, size, "1km+");
  }
}

void Renderer::drawCountCard(int16_t x, const char* name, int count, const char* status) {
  display.drawRoundRect(x, 16, 62, 34, 4, SSD1306_WHITE);
  drawText(x + 5, 20, name);
  char value[5];
  formatCount(value, sizeof(value), count);
  drawText(x + 5, 31, value, count < 100 ? 2 : 1);
  drawTextRight(x + 58, 39, status);
}

void Renderer::drawStopCard(int16_t x, int index) {
  const Stop& stop = scene.stops[index];
  char status[8];
  if (stop.distanceCm > 0) {
    formatDistance(status, sizeof(status), stop.distanceCm);
  } else {
    snprintf(status, sizeof(status), "%s", stop.tally > 0 ? "SCAN" : "IDLE");
  }
  drawCountCard(x, STOP_SHORT_NAME[index], stop.tally, status);
}

void Renderer::drawBootSplash() {
  display.drawBitmap((SCREEN_WIDTH - GABAY_LOGO_WIDTH) / 2,
                     (OLED_HEIGHT - GABAY_LOGO_HEIGHT) / 2,
                     GABAY_LOGO, GABAY_LOGO_WIDTH, GABAY_LOGO_HEIGHT, SSD1306_WHITE);
}

void Renderer::drawStopOption(int16_t y, int stop, const char* name, bool showCount) {
  display.drawRoundRect(0, y, SCREEN_WIDTH, 16, 3, SSD1306_WHITE);
  drawText(7, y + 4, stop == 0 ? "1" : "2");
  drawText(17, y + 4, name);
  if (showCount) {
    char count[5];
    formatCount(count, sizeof(count), scene.stops[stop].tally);
    drawText(123 - std::strlen(count) * 6, y + 4, count);
  }
}

void Renderer::drawScene() {
  display.clearDisplay();
  const View view = scene.view;
  if (view == VIEW_PASSENGER || view == VIEW_DROP_OFF) {
    const bool droppingOff = view == VIEW_DROP_OFF;
    const Stop& stop = scene.stops[scene.selectedStop];
    drawHeader(droppingOff ? "DROP OFF" : "PASSENGER");
    drawStopOption(15, 0, "Fuente Osmena", droppingOff);
    drawStopOption(33, 1, droppingOff ? "JY Sq / Lahug" : "JY Square / Lahug", droppingOff);
    display.drawFastHLine(0, 53, SCREEN_WIDTH, SSD1306_WHITE);
    drawText(2, 56, droppingOff && stop.tally <= 0
                     ? "0 RIDERS  2s DROP=NO" : "2s PASS=YES DROP=NO");
  } else if (view == VIEW_ARRIVAL_B1 || view == VIEW_ARRIVAL_B2) {
    drawArrivalScreen(view == VIEW_ARRIVAL_B1 ? 0 : 1);
  } else {
    switch (view) {
      case PAGE_OVERVIEW:     drawPageOverview();                 break;
      case PAGE_BEACON1:      drawPageBeaconDetail(0)    ;   break;
      case PAGE_BEACON2:      drawPageBeaconDetail(1)    ;   break;
      case PAGE_DRIVER:       drawPageDriver();                   break;
      case PAGE_DIAGNOSTICS:  drawPageDiagnostics();              break;
      case PAGE_SYSTEM:       drawPageSystem();                   break;
      case VIEW_SPLASH:       drawBootSplash();                    break;
      default: break;
    }
  }
}

void Renderer::drawPageOverview() {
  drawHeader("COLON-LAHUG");
  drawStopCard(0, 0);
  drawStopCard(66, 1);
  const int total = scene.totalPassengers;
  char count[5];
  formatCount(count, sizeof(count), total);
  char hint[16];
  snprintf(hint, sizeof(hint), "%s onboard", count);
  drawFooterNav(total > 0 ? hint : "2s PASS/DROP");
}

void Renderer::drawPageBeaconDetail(int index) {
  const Stop& b = scene.stops[index];
  drawHeader(index == 0 ? "STOP 1" : "STOP 2");
  drawText(3, 16, STOP_NAME[index]);
  display.drawFastVLine(87, 26, 24, SSD1306_WHITE);
  char count[5];
  formatCount(count, sizeof(count), b.tally);
  drawTextRight(125, 27, "PAX");
  drawTextRight(125, 36, count, b.tally < 100 ? 2 : 1);

  if (b.distanceCm > 0) {
    char distance[8];
    if (b.distanceCm < 100000) {
      snprintf(distance, sizeof(distance), "%dcm", b.distanceCm);
    } else {
      formatDistance(distance, sizeof(distance), b.distanceCm);
    }
    drawText(3, 27, distance, 2);
    char rssi[20];
    snprintf(rssi, sizeof(rssi), "RSSI %d dBm", b.rssi);
    drawText(3, 44, rssi);
  } else {
    drawText(3, 27, b.tally > 0 ? "SCAN" : "IDLE", 2);
    drawText(3, 44, b.tally > 0 ? "Ranging..." : "No riders");
  }
  drawFooterNav(b.distanceCm > 0 ? b.zone : "Tap PASS/DROP");
}

void Renderer::drawPageDriver() {
  drawHeader("DRIVER");
  drawCountCard(0, "ONBOARD", scene.totalPassengers, "PAX");
  drawCountCard(66, "EXITED", scene.trips, "PAX");
  drawFooterNav(scene.phoneConnected ? "Web online" : "Standalone");
}

void Renderer::drawButtonStatus(int16_t x, const char* label, bool pressed) {
  if (pressed) {
    display.fillRoundRect(x, 37, 29, 14, 3, SSD1306_WHITE);
  } else {
    display.drawRoundRect(x, 37, 29, 14, 3, SSD1306_WHITE);
  }
  const int16_t width = static_cast<int16_t>(std::strlen(label) * 6);
  drawText(x + (29 - width) / 2, 41, label, 1,
           pressed ? SSD1306_BLACK : SSD1306_WHITE);
}

void Renderer::drawPageDiagnostics() {
  drawHeader("DIAGNOSTICS");
  char oled[12];
  snprintf(oled, sizeof(oled), "OLED 0x%02X", static_cast<unsigned int>(scene.address));
  drawText(2, 16, oled);
  drawTextRight(126, 16, scene.uwbReady ? "UWB OK" : "UWB OFF");
  drawText(2, 27, "BUTTONS");
  drawTextRight(126, 27, scene.beepOn ? "BUZZ ON" : "BUZZ IDLE");
  drawButtonStatus(17, "PASS", scene.passPressed);
  drawButtonStatus(81, "DROP", scene.dropPressed);
  drawFooterNav("Tap PASS/DROP");
}

void Renderer::drawPageSystem() {
  drawHeader("SYSTEM");
  const unsigned long uptime = scene.uptime;
  char value[20];
  drawText(2, 16, "Firmware");
  drawTextRight(126, 16, firmwareVersion);
  drawText(2, 25, "Uptime");
  snprintf(value, sizeof(value), "%02lu:%02lu:%02lu", uptime / 3600,
           (uptime % 3600) / 60, uptime % 60);
  drawTextRight(126, 25, value);
  drawText(2, 34, "Network");
  drawTextRight(126, 34, networkId);
  drawText(2, 43, "Free RAM");
  snprintf(value, sizeof(value), "%lu B", static_cast<unsigned long>(scene.freeHeap));
  drawTextRight(126, 43, value);
  drawFooterNav("Tap PASS/DROP");
}

void Renderer::drawArrivalScreen(int index) {
  const Stop& b = scene.stops[index];
  drawHeader("IN RANGE");
  drawText(3, 17, STOP_SHORT_NAME[index], 2);
  char count[5];
  formatCount(count, sizeof(count), b.tally);
  char waiting[16];
  snprintf(waiting, sizeof(waiting), "%s waiting", count);
  drawText(3, 39, waiting);
  char distance[8];
  formatDistance(distance, sizeof(distance), b.distanceCm);
  drawTextRight(125, 39, distance);
  display.fillRect(0, 53, SCREEN_WIDTH, 11, SSD1306_WHITE);
  drawText(13, 55, "EXIT WHEN STOPPED", 1, SSD1306_BLACK);
}

}  // namespace

void begin(int sda, int scl, const char* firmwareVersion, const char* networkId) {
  if (!renderer.display.allocate()) return;
  sceneQueue = xQueueCreate(1, sizeof(Request));
  if (!sceneQueue) {
    renderer.display.release();
    return;
  }
  renderer.firmwareVersion = firmwareVersion;
  renderer.networkId = networkId;
  pinSda = sda;
  pinScl = scl;
  // The classic dual-core board runs the Arduino input and UWB loop on core 1.
#if LAKBAY_PRESENTATION_FIRMWARE
  // The worker also holds an incoming host framebuffer on its stack.
  constexpr uint32_t taskStackBytes = 6144 + 32;
#else
  constexpr uint32_t taskStackBytes = 5120;
#endif
  if (xTaskCreatePinnedToCore(run, "oled", taskStackBytes, nullptr, 1, nullptr, 0) != pdPASS) {
    vQueueDelete(sceneQueue);
    sceneQueue = nullptr;
    renderer.display.release();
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
bool submitHostFrame(const OledFrame& frame, bool full) {
  if (!sceneQueue) return false;
  request.hostMode = true;
  request.hostFrame = frame;
  if (full) ++request.fullFrames;
  return xQueueOverwrite(sceneQueue, &request) == pdPASS;
}
#endif

void requestResync() {
  if (!sceneQueue) return;
  ++request.resync;
  xQueueOverwrite(sceneQueue, &request);
}

uint8_t address() { return panelAddress.load(); }

bool ready() { return address() != 0; }

Stats stats() {
  const int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&metricsLock);
  Stats result = metrics.data;
  for (int64_t frame : metrics.recentFrames) {
    if (frame > 0 && now - frame < ONE_SECOND_US) ++result.fps;
  }
  portEXIT_CRITICAL(&metricsLock);
  return result;
}

const char* controller() {
#if defined(LAKBAY_OLED_SH1106) && LAKBAY_OLED_SH1106
  return "SH1106";
#else
  return "SSD1306";
#endif
}

}  // namespace oled
