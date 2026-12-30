#include <cassert>
#include <cstdint>
#include "../firmware/main_device/navigation.h"
#include "../firmware/main_device/uwb_distance.h"

using nav::Effect;
using nav::Gesture;

static void debouncingAndOverlap() {
  nav::Buttons keys;
  auto poll = [&](uint32_t time, bool left, bool right) { return keys.poll(left, right, time); };
  keys.begin(false, false);
  assert(poll(5, true, false) == Gesture::None);
  assert(poll(11, false, false) == Gesture::None);
  assert(poll(20, true, false) == Gesture::None);
  assert(poll(50, true, false) == Gesture::None);
  assert(keys.passPressed());
  assert(poll(77, false, false) == Gesture::None);
  assert(poll(84, true, false) == Gesture::None);
  assert(poll(88, false, false) == Gesture::None);
  assert(poll(118, false, false) == Gesture::PassengerTap);
  assert(poll(149, false, false) == Gesture::None);

  // The other input glitches just as the left hold reaches its deadline.
  assert(poll(200, true, false) == Gesture::None);
  assert(poll(230, true, false) == Gesture::None);
  assert(poll(2199, true, true) == Gesture::None);
  assert(poll(2200, true, true) == Gesture::None);
  assert(poll(2201, true, false) == Gesture::PassengerHold);
  assert(poll(2500, true, false) == Gesture::None);
  assert(poll(2600, false, false) == Gesture::None);
  assert(poll(2630, false, false) == Gesture::None);

  // A genuine chord at the same boundary must suppress both until release.
  assert(poll(3000, true, false) == Gesture::None);
  assert(poll(3030, true, false) == Gesture::None);
  assert(poll(4999, true, true) == Gesture::None);
  assert(poll(5000, true, true) == Gesture::None);
  assert(poll(5029, true, true) == Gesture::None);
  assert(poll(6000, false, true) == Gesture::None);
  assert(poll(6030, false, true) == Gesture::None);
  assert(poll(9000, false, false) == Gesture::None);
  assert(poll(9030, false, false) == Gesture::None);
  assert(poll(9100, false, true) == Gesture::None);
  assert(poll(9130, false, true) == Gesture::None);
  assert(poll(9200, false, false) == Gesture::None);
  assert(poll(9230, false, false) == Gesture::DropOffTap);
}

static void heldAtBootAndMillisWrap() {
  nav::Buttons keys;
  keys.begin(false, true);
  assert(keys.poll(false, true, 3000) == Gesture::None);
  assert(keys.poll(false, false, 3001) == Gesture::None);
  assert(keys.poll(false, false, 3031) == Gesture::None);
  const uint32_t start = UINT32_MAX - 64;
  assert(keys.poll(false, true, start) == Gesture::None);
  assert(keys.poll(false, true, start + 30) == Gesture::None);
  assert(keys.poll(false, true, start + 1999) == Gesture::None);
  // A release edge at the threshold with no intervening deadline poll.
  assert(keys.poll(false, false, start + 2000) == Gesture::None);
  assert(keys.poll(false, false, start + 2030) == Gesture::DropOffHold);
  assert(keys.poll(false, false, start + 2060) == Gesture::None);
}

static void dashboardsArrivalsAndTransactions() {
  nav::Navigation n;
  n.observe(false, false, true);
  assert(n.apply(Gesture::PassengerTap, false) == Effect::PageChanged);
  assert(n.view() == oled::PAGE_SYSTEM);
  assert(n.apply(Gesture::DropOffTap, false) == Effect::PageChanged);
  assert(n.view() == oled::PAGE_OVERVIEW);
  n.observe(true, false, true);
  assert(n.view() == oled::VIEW_ARRIVAL_B1);
  n.apply(Gesture::DropOffTap, false);
  n.observe(true, false, true);
  assert(n.view() == oled::PAGE_BEACON1);
  n.observe(true, true, true);
  assert(n.view() == oled::PAGE_BEACON1);
  n.observe(false, true, true);
  assert(n.view() == oled::VIEW_ARRIVAL_B2);
  n.apply(Gesture::DropOffHold, false);
  assert(n.view() == oled::VIEW_DROP_OFF && n.selectedStop() == 1);
  n.setPage(oled::PAGE_SYSTEM);
  n.observe(true, false, true);
  assert(n.view() == oled::VIEW_DROP_OFF && n.selectedStop() == 1);
  assert(n.apply(Gesture::PassengerHold, false) == Effect::None);
  assert(n.view() == oled::VIEW_DROP_OFF);
  assert(n.apply(Gesture::PassengerTap, true) == Effect::SelectionChanged);
  assert(n.selectedStop() == 0);
  assert(n.apply(Gesture::PassengerHold, true) == Effect::DropOff);
  assert(n.view() == oled::VIEW_ARRIVAL_B1);
  n.observe(false, false, true);
  assert(n.view() == oled::PAGE_SYSTEM);
  n.apply(Gesture::PassengerHold, false);
  assert(n.view() == oled::VIEW_PASSENGER && n.selectedStop() == 0);
  n.apply(Gesture::DropOffTap, false);
  assert(n.selectedStop() == 1);
  assert(n.apply(Gesture::PassengerHold, false) == Effect::Board);
  assert(n.view() == oled::PAGE_SYSTEM);
  n.apply(Gesture::PassengerHold, false);
  assert(n.apply(Gesture::DropOffHold, false) == Effect::None);
  assert(n.view() == oled::PAGE_SYSTEM);
}

static void interruptedConfirmation() {
  nav::Navigation n;
  nav::Buttons keys;
  keys.begin(false, false);
  n.observe(false, false, true);
  n.apply(Gesture::PassengerHold, false);
  n.apply(Gesture::DropOffTap, false);
  assert(n.selectedStop() == 1);
  assert(keys.poll(true, false, 100) == Gesture::None);
  assert(keys.poll(true, false, 130) == Gesture::None);
  assert(n.observe(false, false, false));
  keys.discardUntilReleased();
  assert(n.view() == oled::PAGE_OVERVIEW);
  assert(n.apply(Gesture::PassengerHold, false) == Effect::None);
  assert(n.view() == oled::PAGE_OVERVIEW);
  n.observe(false, false, true);
  assert(keys.poll(true, false, 2200) == Gesture::None);
  assert(keys.poll(false, false, 2400) == Gesture::None);
  assert(keys.poll(false, false, 2430) == Gesture::None);
  assert(n.view() == oled::PAGE_OVERVIEW);
  assert(keys.poll(true, false, 2600) == Gesture::None);
  assert(keys.poll(true, false, 2630) == Gesture::None);
  const Gesture fresh = keys.poll(true, false, 4600);
  assert(fresh == Gesture::PassengerHold);
  assert(n.apply(fresh, false) == Effect::None);
  assert(n.view() == oled::VIEW_PASSENGER && n.selectedStop() == 0);
  n.reset();
  assert(n.view() == oled::PAGE_OVERVIEW);
}

static void steadierRangingAndArrival() {
  nav::Navigation navigation;
  UwbDistance fuente, lahug;
  uint32_t now = 0;
  auto readFuente = [&](int cm) {
    fuente.observe(cm, now);
    navigation.observe(fuente.arrived(), lahug.arrived(), true);
    now += 120;
  };

  for (int cm : {50, 48, 1, 52, 51, 49, 50}) {
    readFuente(cm);
    assert(navigation.view() == oled::PAGE_OVERVIEW);
  }
  assert(fuente.displayCm() == 50);
  assert(lahug.displayCm() == -1);

  for (int i = 0; i < 4; ++i) {
    readFuente(10);
    assert(navigation.view() == oled::PAGE_OVERVIEW);
  }
  readFuente(10);
  assert(navigation.view() == oled::VIEW_ARRIVAL_B1);
  assert(fuente.displayCm() == 10);

  for (int cm : {9, 10, 11, 10, 60, 9, 0, 8, 9, 10, 9}) {
    readFuente(cm);
    assert(navigation.view() == oled::VIEW_ARRIVAL_B1);
    assert(fuente.displayCm() == 10);
  }
  for (int i = 0; i < 6; ++i) readFuente(1);
  assert(navigation.view() == oled::VIEW_ARRIVAL_B1);
  assert(fuente.displayCm() == 1);

  for (int i = 0; i < 4; ++i) {
    readFuente(11);
    assert(navigation.view() == oled::VIEW_ARRIVAL_B1);
    assert(fuente.displayCm() == 1);
  }
  readFuente(11);
  assert(navigation.view() == oled::PAGE_OVERVIEW);
  assert(fuente.displayCm() == 11);

  for (int i = 0; i < 5; ++i) readFuente(8);
  assert(navigation.view() == oled::VIEW_ARRIVAL_B1);
  fuente.expire(now + 1500);
  navigation.observe(fuente.arrived(), lahug.arrived(), true);
  assert(navigation.view() == oled::PAGE_OVERVIEW);
  readFuente(8);
  assert(fuente.displayCm() == -1);
}

int main() {
  debouncingAndOverlap();
  heldAtBootAndMillisWrap();
  dashboardsArrivalsAndTransactions();
  interruptedConfirmation();
  steadierRangingAndArrival();
  oled::View page = oled::PAGE_SYSTEM;
  const char* invalid[] = {"", "abc", "1x", "-1", "6", "3000000000"};
  for (const char* text : invalid) {
    assert(!nav::parsePage(text, page));
    assert(page == oled::PAGE_SYSTEM);
  }
  assert(nav::parsePage("01", page) && page == oled::PAGE_BEACON1);
  assert(nav::parsePage("0", page) && page == oled::PAGE_OVERVIEW);
}
