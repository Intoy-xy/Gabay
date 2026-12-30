# Gabay

Gabay is a jeepney transit prototype for Cebu’s Route 17B (Colon–Lahug). Passengers select where to get off, drivers see how many riders are getting off at each stop, and ESP32 devices use UWB beacons to alert riders when they arrive.

When a passenger changes their mind, Gabay moves their request to the new stop. The driver still sees one rider. When the passenger confirms their exit, the dashboard removes the request and adds one drop-off to the trip record.

[Try the demo](#try-the-demo) · [How it works](#how-it-works) · [Build and test](#build-and-test)

| Passenger arriving at a stop | Driver following the same ride |
| --- | --- |
| <img src="docs/passenger.png" width="230" alt="Passenger view showing the selected stop in arrival range at 0.08 m"> | <img src="docs/driver.png" width="520" alt="Driver dashboard showing one rider at the selected stop and zero at the other stop"> |

Both views show the same simulated trip. The distance is the gap between the onboard radio and the stop beacon. The **1–10 cm** arrival zone is calibrated for a tabletop prototype.

## Try the demo

Use Python 3.10 or newer. The demo runs on one computer with simulated beacon readings and temporary trip records.

```sh
git clone https://github.com/Intoy-xy/Gabay.git
cd Gabay
```

**Windows PowerShell**

```powershell
.\Start-Gabay.cmd --demo
```

The launcher creates a virtual environment and installs the Python dependencies on first use.

**macOS or Linux**

```sh
python3 -m venv .venv
source .venv/bin/activate
python -m pip install -r processor/requirements.txt
LAKBAY_SIMULATE=1 python processor/server.py
```

### Follow one trip

1. Open [Gabay](http://127.0.0.1:8000) in a regular browser window and an incognito window. Use separate browser sessions so each view keeps its own role.
2. In the regular window, continue as a **passenger**, choose a stop and select **Fuente Osmeña Circle**. In the other window, continue as a **driver**. Look for one rider beside that stop.
3. Change the destination to **JY Square**. The count moves to the second stop. Watch the simulated distance cycle until the passenger sees **In arrival range**.
4. Select **Use exit placard**, expand the manual entry option and enter `LK-PUJ-CEB1024-EXIT` from the [demo placard](http://127.0.0.1:8000/exit_qr_placard.html). Confirm the drop-off if prompted.
5. Check the driver's dashboard for **0 riders** and **1 confirmed drop-off**. Open **Trip history** on the passenger side to see the receipt.

Stop the server with Ctrl+C. Each demo launch starts a new set of ride records. The example vehicle, driver details, rewards and cash-outs are for local demonstrations. No money changes hands.

## How it works

| Component | Responsibility |
| --- | --- |
| [Onboard ESP32](firmware/main_device/main_device.cpp) | Ranges the selected beacons, drives the display and buzzer, and accepts button input from riders travelling without a phone. |
| [Stop beacons](firmware/beacon/) | Two ESP32-C3 boards respond to ultra-wideband (UWB) ranging requests, one board per monitored stop. |
| [Python service](processor/server.py) | Receives USB serial events, manages ride sessions and sends live updates to the browser over WebSockets. |
| [Passenger and driver views](webapp/) | Share a web interface for stop selection, driver counts, exit QR scanning and ride history. |
| [Android and iOS](mobile/) | Wrap the shared interface with Capacitor. Phones use Bluetooth Low Energy (BLE) to communicate with the onboard ESP32, which relays requests to the laptop over USB. |

**Why filter the distance?** A single noisy measurement can trigger a false arrival. The [firmware](firmware/main_device/uwb_distance.h) takes the median of five readings, waits for three consecutive results before changing arrival state, and clears stale readings after 1.5 seconds. The browser demo feeds synthetic measurements directly to the Python service. It exercises the ride workflow and dashboard independently of radio performance.

**Why confirm the exit?** A beacon tells Gabay the vehicle is near a stop. A passenger can still stay on board. The [ride manager](processor/tally_manager.py) keeps the request active until an exit is recorded. An exit QR scan or manual code completes an app ride. The driver can use the onboard buttons to record a phone-free rider's exit.

## Build and test

### Software checks

Use the Python environment from setup and Node.js 24. On Windows, use `.venv\Scripts\python.exe` in place of `python` below.

```sh
python -m pip install -r tests/requirements.txt
python -m unittest discover -s tests -p "test_*.py"
node --test tests/test_app_flow.cjs
```

The tests cover stop changes, duplicate exit requests, driver points, serial and BLE messages, and passenger and driver interactions. The C++ checks also run on a desktop with a C++17 compiler.

```sh
# Bash with g++
for source in tests/*_test.cpp; do
  g++ -std=c++17 -Itests/oled_fake "$source" -o /tmp/gabay-check && /tmp/gabay-check || exit 1
done
```

### Onboard hardware

Install PlatformIO Core and build the onboard controller and both beacons from the repository root.

```sh
pio run -e main_device_tft -e beacon -e beacon2
```

[PlatformIO configuration](platformio.ini) defines the ESP32 TFT and OLED options and assigns each beacon its own ID. The [onboard controller](firmware/main_device/main_device.cpp) and [beacon firmware](firmware/beacon/beacon.cpp) list the pin assignments. The two beacons use different UART pins.

With the programmed onboard ESP32 connected over USB, run `.\Start-Gabay.cmd` on Windows or `python processor/server.py` in an activated environment. The driver dashboard runs on the laptop at [127.0.0.1:8000](http://127.0.0.1:8000). Open the native app nearby and allow Bluetooth access.

### Mobile builds

- **Android** — From `mobile/`, run `npm ci`, then `npx cap sync android`. With JDK 21 and Android SDK 36 installed, run `.\gradlew.bat :app:testDebugUnitTest :app:assembleDebug` from `mobile/android/` on Windows.
- **iOS** — Run `bash mobile/build-ios-ipa.sh` from the repository root on a Mac with Xcode 26. The [manual iOS workflow](.github/workflows/build-ios.yml) runs the ride checks and produces an unsigned IPA. Installation on a device requires signing the app and its Live Activity extension.
