#pragma once

#include <cstdint>
#include "oled_ui.h"

namespace nav {

enum class Gesture { None, PassengerTap, DropOffTap, PassengerHold, DropOffHold };

class Buttons {
public:
  void begin(bool passengerDown, bool dropDown) {
    passenger_.begin(passengerDown);
    drop_.begin(dropDown);
    pending_ = Gesture::None;
    suppressed_ = passengerDown || dropDown;
  }

  void discardUntilReleased() {
    pending_ = Gesture::None;
    suppressed_ = true;
  }

  Gesture poll(bool passengerDown, bool dropDown, uint32_t now) {
    const Edge p = passenger_.poll(passengerDown, now);
    const Edge d = drop_.poll(dropDown, now);
    if (passenger_.pressed && drop_.pressed) discardUntilReleased();
    if (suppressed_) {
      suppressed_ = passengerDown || dropDown || passenger_.pressed || drop_.pressed;
      return Gesture::None;
    }

    if (p == Edge::Tap) pending_ = Gesture::PassengerTap;
    if (p == Edge::Hold) pending_ = Gesture::PassengerHold;
    if (d == Edge::Tap) pending_ = Gesture::DropOffTap;
    if (d == Edge::Hold) pending_ = Gesture::DropOffHold;
    // Wait for a possible second press to settle before delivering the first
    // gesture. A short glitch cannot cancel it, while a real chord is ignored.
    if (passengerDown != passenger_.pressed || dropDown != drop_.pressed) return Gesture::None;
    const Gesture ready = pending_;
    pending_ = Gesture::None;
    return ready;
  }

  bool passPressed() const { return passenger_.pressed; }
  bool dropPressed() const { return drop_.pressed; }

private:
  enum class Edge { None, Tap, Hold };
  static constexpr uint32_t DebounceMs = 30;
  static constexpr uint32_t HoldMs = 2000;
  struct Key {
    bool raw = false;
    bool pressed = false;
    bool handled = false;
    uint32_t changedAt = 0;
    uint32_t pressedAt = 0;

    void begin(bool down) { raw = pressed = handled = down; }

    Edge poll(bool down, uint32_t now) {
      if (down != raw) {
        raw = down;
        changedAt = now;
      }
      if (now - changedAt < DebounceMs) return Edge::None;
      if (raw != pressed) {
        pressed = raw;
        if (!pressed) {
          if (handled) return Edge::None;
          return changedAt - pressedAt >= HoldMs ? Edge::Hold : Edge::Tap;
        }
        pressedAt = changedAt;
        handled = false;
      }
      if (pressed && !handled && now - pressedAt >= HoldMs) {
        handled = true;
        return Edge::Hold;
      }
      return Edge::None;
    }
  };
  Key passenger_;
  Key drop_;
  Gesture pending_ = Gesture::None;
  bool suppressed_ = false;
};

enum class Effect { None, PageChanged, SelectionChanged, Board, DropOff };

class Navigation {
public:
  oled::View view() const { return view_; }
  oled::View page() const { return page_; }
  uint8_t selectedStop() const { return selected_; }

  // True means an open transaction was cancelled. Its held keys must be released.
  bool observe(bool fuenteArrived, bool lahugArrived, bool displayOnline) {
    const auto arrival = fuenteArrived == lahugArrived ? Arrival::None :
                         fuenteArrived ? Arrival::Fuente : Arrival::Lahug;
    if (arrival != arrival_) dismissed_ = false;
    arrival_ = arrival;
    online_ = displayOnline;
    const bool cancelled = picking() && !online_;
    if (!picking() || cancelled) showDashboard();
    return cancelled;
  }

  void reset() {
    arrival_ = Arrival::None;
    dismissed_ = false;
    view_ = page_;
  }

  void setPage(oled::View page) {
    page_ = page;
    if (!picking()) showDashboard();
  }

  Effect apply(Gesture gesture, bool canDropSelected) {
    if (gesture == Gesture::None) return Effect::None;
    const bool passenger = gesture == Gesture::PassengerHold || gesture == Gesture::PassengerTap;
    const bool hold = gesture == Gesture::PassengerHold || gesture == Gesture::DropOffHold;
    if (picking()) {
      if (!hold) {
        selected_ = passenger ? 0 : 1;
        return Effect::SelectionChanged;
      }
      if (!passenger) {
        showDashboard();
        return Effect::None;
      }
      const bool dropping = view_ == oled::VIEW_DROP_OFF;
      if (dropping && !canDropSelected) return Effect::None;
      showDashboard();
      return dropping ? Effect::DropOff : Effect::Board;
    }

    if (hold) {
      if (online_) {
        view_ = passenger ? oled::VIEW_PASSENGER : oled::VIEW_DROP_OFF;
        selected_ = !passenger && arrival_ == Arrival::Lahug ? 1 : 0;
      }
      return Effect::None;
    }
    dismissed_ = arrival_ != Arrival::None;
    const int step = passenger ? -1 : 1;
    setPage(static_cast<oled::View>((page_ + step + oled::PAGE_COUNT) % oled::PAGE_COUNT));
    return Effect::PageChanged;
  }

private:
  enum class Arrival { None, Fuente, Lahug };
  bool picking() const { return view_ == oled::VIEW_PASSENGER || view_ == oled::VIEW_DROP_OFF; }
  void showDashboard() {
    view_ = page_;
    if (!dismissed_ && arrival_ == Arrival::Fuente) view_ = oled::VIEW_ARRIVAL_B1;
    if (!dismissed_ && arrival_ == Arrival::Lahug) view_ = oled::VIEW_ARRIVAL_B2;
  }

  oled::View page_ = oled::PAGE_OVERVIEW;
  oled::View view_ = oled::PAGE_OVERVIEW;
  Arrival arrival_ = Arrival::None;
  bool dismissed_ = false;
  bool online_ = false;
  uint8_t selected_ = 0;
};

inline bool parsePage(const char* text, oled::View& page) {
  if (!*text) return false;
  unsigned value = 0;
  for (; *text; ++text) {
    if (*text < '0' || *text > '9') return false;
    value = value * 10 + static_cast<unsigned>(*text - '0');
    if (value >= oled::PAGE_COUNT) return false;
  }
  page = static_cast<oled::View>(value);
  return true;
}

}  // namespace nav
