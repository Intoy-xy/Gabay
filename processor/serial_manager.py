"""
Gabay - Serial Interface Manager
Manages bidirectional USB-CDC communication with the ESP32 DevKit Main Device.
Includes automatic COM port detection and an explicit hardware-free demo mode.
"""

import json
import os
import threading
import time
import serial
import serial.tools.list_ports

class SerialManager:
    def __init__(self, port="COM3", baud=115200, on_telemetry=None, on_event=None,
                 fixed_port=None):
        self.port = port
        self.fixed_port = fixed_port
        self.baud = baud
        self.on_telemetry = on_telemetry
        self.on_event = on_event

        self.ser = None
        self.running = False
        self.simulated = False
        self.thread = None
        self.write_lock = threading.Lock()

    def start(self):
        self.running = True
        self.thread = threading.Thread(target=self._run_loop, daemon=True)
        self.thread.start()

    def stop(self):
        self.running = False
        if self.ser and self.ser.is_open:
            try:
                self.ser.close()
            except Exception:
                pass

    def send_command(self, cmd: str):
        serial_port = self.ser
        if serial_port and serial_port.is_open:
            try:
                # A laptop restart may leave an incomplete packet at the ESP32.
                prefix = "\n" if cmd == "CMD:LINK" else ""
                with self.write_lock:
                    serial_port.write((prefix + cmd.strip() + "\n").encode("utf-8"))
                if not cmd.startswith("BLE:"):
                    print(f"[SERIAL OUT] {cmd}")
            except Exception as e:
                print(f"[SERIAL ERR] Failed sending: {e}")
        elif self.simulated and not cmd.startswith("BLE:"):
            print(f"[SIMULATED SERIAL OUT] {cmd}")

    def _auto_detect_port(self):
        ports = list(serial.tools.list_ports.comports())
        for p in ports:
            # Common ESP32 USB-to-UART identifiers (CP210x, CH340, FTDI, USB Serial)
            desc = (p.description or "").lower()
            if any(k in desc for k in ["cp210", "ch340", "ch910", "usb-serial", "esp32", "uart"]):
                return p.device
        return None

    def _run_loop(self):
        if os.environ.get("LAKBAY_SIMULATE") == "1":
            self.simulated = True
            while self.running:
                self._run_simulated_cycle()
                time.sleep(0.1)
            return

        disconnected = False
        while self.running:
            # 1. Try connecting to hardware
            detected_port = self.fixed_port or self._auto_detect_port() or self.port
            try:
                self.ser = serial.Serial(detected_port, self.baud, timeout=1.0, write_timeout=0.25)
                print(f"[SERIAL] Connected to ESP32 Main Device on {detected_port} @ {self.baud} baud")
                disconnected = False
                self.simulated = False

                # Also handshake on boards that stay powered through a USB reconnect.
                self.send_command("CMD:LINK")
                while self.running and self.ser.is_open:
                    line = self.ser.readline().decode("utf-8", errors="ignore").strip()
                    if line:
                        self._handle_incoming_line(line)
            except Exception as e:
                if self.ser:
                    self.ser.close()
                    self.ser = None
                if not disconnected:
                    print(f"[SERIAL] Device unavailable: {e}")
                    disconnected = True
                time.sleep(0.1)

    def _handle_incoming_line(self, line: str):
        try:
            if line.startswith("BLE:"):
                _, address, packet = line.split(":", 2)
                if (address.isascii() and address.isdecimal() and 1 <= int(address) <= 65535
                        and len(packet.encode()) <= 1024 and self.on_event
                        and (packet == "DISCONNECT" or packet.startswith("{"))):
                    self.on_event({"ble_link": int(address), "packet": packet})
                return
            if line.startswith("{") and line.endswith("}"):
                data = json.loads(line)
                if ("beacon" in data and "dist_cm" in data) or ("heartbeat" in data):
                    if self.on_telemetry:
                        self.on_telemetry(data)
                elif "event" in data or "ack" in data or data.get("status") == "ready":
                    if self.on_event:
                        self.on_event(data)
        except Exception:
            pass

    def _run_simulated_cycle(self):
        """Generates realistic transit telemetry for UI demo when ESP32 is unattached."""
        static_counter = getattr(self, "_sim_counter", 0) + 1
        self._sim_counter = static_counter

        # Approach and arrive at each beacon before switching to the next one.
        cycle_pos = (static_counter % 80)
        stop_progress = cycle_pos % 40
        sim_dist = max(8, 450 - stop_progress * 12)

        sim_packet = {
            "beacon": "BEACON01" if cycle_pos < 40 else "BEACON02",
            "dist_cm": sim_dist,
            "rssi": -65 - int(sim_dist / 10),
            "simulated": True
        }
        if self.on_telemetry:
            self.on_telemetry(sim_packet)
