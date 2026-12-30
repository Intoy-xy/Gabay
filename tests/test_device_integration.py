"""Exercise real serial JSON dispatch, REST endpoints and WebSocket state with isolated ride data."""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "processor"))
from fastapi.testclient import TestClient
import server
from serial_manager import SerialManager
from tally_manager import TallyManager


class DeviceIntegrationTest(unittest.TestCase):
    def test_server_handshake_leaves_oled_on_the_device(self):
        script = """
import server
from unittest.mock import patch

with patch.object(server.serial_mgr, "send_command") as send:
    server.handle_serial_event({"status": "ready", "fw_ver": "test"})
    commands = [call.args[0] for call in send.call_args_list]
    assert len(commands) == 2, commands
    assert commands[0].startswith("CMD:SET_TALLY:"), commands
    assert commands[1] == "CMD:PHONE:0", commands
"""
        result = subprocess.run(
            [sys.executable, "-B", "-c", script],
            cwd=os.path.join(os.path.dirname(__file__), "..", "processor"),
            env={**os.environ, "LAKBAY_PRESENTATION": "1"},
            capture_output=True, text=True, timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_simulation_reaches_both_stops(self):
        packets = []
        simulation = SerialManager(on_telemetry=packets.append)
        for _ in range(80):
            simulation._run_simulated_cycle()

        for beacon in ("BEACON01", "BEACON02"):
            distances = [p["dist_cm"] for p in packets if p["beacon"] == beacon]
            self.assertTrue(any(1 <= distance <= 10 for distance in distances), beacon)
        self.assertTrue(all(p["simulated"] for p in packets))

    def test_selected_stop_dropoff_removes_one_phone_free_rider_without_ranging(self):
        with tempfile.TemporaryDirectory() as folder:
            with patch.multiple("tally_manager", **{
                key: os.path.join(folder, key) for key in ("ACTIVE_FILE", "DRIVER_FILE", "HISTORY_FILE")
            }):
                tally = TallyManager()
                link = SerialManager(on_event=server.handle_serial_event)
                with patch.multiple(server, tally_mgr=tally, serial_mgr=link,
                                    last_range={"b1": 0.0, "b2": 0.0},
                                    live_state=server.live_state.copy()), patch.object(link, "send_command") as send:
                    def emit(event, **data):
                        link._handle_incoming_line(json.dumps({"event": event, **data}))

                    emit("button_passenger", beacon="BEACON01")
                    emit("button_passenger", beacon="BEACON02")
                    emit("button_passenger", beacon="BEACON02")
                    tally.pin_destination("app-rider", "BEACON02")
                    send.reset_mock()

                    emit("button_dropoff", beacon="BEACON02")

                    self.assertEqual((tally.tally_b1, tally.tally_b2), (1, 2))
                    send.assert_called_once_with("CMD:SET_TALLY:1:2:1:1")
                    [record] = TallyManager().get_commute_history()
                    self.assertEqual(record["destination"], "JY Square / Lahug Terminal (Beacon 02)")
                    self.assertEqual(record["passenger_type"], "PHONELESS_BUTTON")
                    self.assertEqual(record["verification_type"], "PHYSICAL_BUTTON_CONFIRMED")
                    self.assertIsNone(record["uwb_distance_m"])

                    emit("button_dropoff", beacon="BEACON02")
                    send.assert_called_with("CMD:SET_TALLY:1:1:1:0")
                    for invalid_or_empty_selection in ({}, {"beacon": "BEACON03"}, {"beacon": "BEACON02"}):
                        with self.subTest(selection=invalid_or_empty_selection):
                            send.reset_mock()
                            emit("button_dropoff", **invalid_or_empty_selection)
                            send.assert_called_once_with("CMD:SET_TALLY:1:1:1:0")
                            self.assertEqual(len(tally.get_commute_history()), 2)

                    emit("button_dropoff", beacon="BEACON01")
                    send.assert_called_with("CMD:SET_TALLY:0:1:0:0")
                    self.assertEqual(tally.get_passenger_ride("app-rider"),
                                     {"status": "PINNED", "beacon_id": "BEACON02"})

    def test_mixed_boarding_and_group_exit(self):
        with tempfile.TemporaryDirectory() as folder:
            with patch.multiple("tally_manager", **{
                key: os.path.join(folder, key) for key in ("ACTIVE_FILE", "DRIVER_FILE", "HISTORY_FILE")
            }), patch.multiple(server, tally_mgr=None, last_range={"b1": 0.0, "b2": 0.0},
                               live_state=server.live_state.copy(), last_range_source="unavailable",
                               device_simulating=False), patch.object(
                server.serial_mgr, "start"
            ), patch.object(server.serial_mgr, "send_command") as send:
                server.tally_mgr = TallyManager()
                with TestClient(server.app) as app, app.websocket_connect("/ws") as ws:
                    def emit(**data):
                        server.serial_mgr._handle_incoming_line(json.dumps(data))
                        app.get("/api/state")  # Flush work queued to the application loop.

                    def pin(stop):
                        return app.post("/api/pin", json={"session_id": "phone", "beacon_id": stop}).json()

                    def ride():
                        return app.get("/api/passenger/ride", params={"session_id": "phone"}).json()

                    self.assertEqual(ride(), {"status": "NO_ACTIVE_TRIP"})
                    pin("BEACON01")
                    send.assert_called_with("CMD:SET_TALLY:1:0:0:0")
                    self.assertEqual(ride(), {"status": "PINNED", "beacon_id": "BEACON01"})
                    self.assertTrue(pin("BEACON01")["already_pinned"])
                    pin("BEACON02")
                    send.assert_called_with("CMD:SET_TALLY:0:1:0:0")
                    send.reset_mock()
                    emit(event="dropoff_manual", target="B2", remaining=0)
                    send.assert_called_once_with("CMD:SET_TALLY:0:1:0:0")
                    self.assertEqual(ride(), {"status": "PINNED", "beacon_id": "BEACON02"})
                    emit(beacon="BEACON02", dist_cm=8)
                    send.reset_mock()
                    emit(event="dropoff_b2", group=False, removed=1, remaining=0)
                    send.assert_called_once_with("CMD:SET_TALLY:0:1:0:0")
                    self.assertEqual(ride(), {"status": "PINNED", "beacon_id": "BEACON02"})
                    for _ in range(2):
                        emit(event="button_passenger", beacon="BEACON02")
                    send.assert_called_with("CMD:SET_TALLY:0:3:0:2")
                    self.assertEqual(TallyManager().tally_b2, 3)
                    emit(status="ready")
                    self.assertEqual(send.call_args_list[-2].args[0], "CMD:SET_TALLY:0:3:0:2")
                    for dist, expected in [(0, "OUT_OF_RANGE"), (1, "ARRIVED"), (10, "ARRIVED"),
                                           (11, "APPROACHING"), (50, "APPROACHING")]:
                        emit(beacon="BEACON02", dist_cm=dist)
                        self.assertEqual(app.get("/api/state").json()["state"]["b2_proximity"], expected)
                    for raw, filtered, arrived, expected in [
                        (8, -1, False, "OUT_OF_RANGE"),
                        (8, 8, False, "APPROACHING"),
                        (8, 8, True, "ARRIVED"),
                        (50, 9, True, "ARRIVED"),
                        (11, 11, False, "APPROACHING"),
                    ]:
                        emit(beacon="BEACON02", dist_cm=raw, filtered_cm=filtered, arrived=arrived)
                        state = app.get("/api/state").json()["state"]
                        self.assertEqual(state["b2_proximity"], expected)
                        if filtered > 0:
                            self.assertEqual(state["b2_raw_cm"], raw)
                            self.assertEqual(state["b2_dist_m"], filtered / 100)
                    send.reset_mock()
                    emit(event="dropoff_b2", group=True, removed=3, remaining=0)
                    send.assert_called_once_with("CMD:SET_TALLY:0:3:0:2")
                    self.assertEqual(app.get("/api/state").json()["total_commuters"], 3)
                    emit(beacon="BEACON02", dist_cm=8)
                    server.last_range["b2"] -= server.RANGE_TIMEOUT_S + 0.1
                    emit(event="dropoff_b2", group=True, removed=3, remaining=0)
                    self.assertEqual(app.get("/api/state").json()["total_commuters"], 3)
                    emit(beacon="BEACON02", dist_cm=8)
                    emit(beacon="BEACON01", dist_cm=8)
                    send.reset_mock()
                    emit(event="dropoff_b2", group=True, removed=3, remaining=0)
                    send.assert_called_once_with("CMD:SET_TALLY:0:3:0:2")
                    self.assertEqual(app.get("/api/state").json()["total_commuters"], 3)
                    emit(beacon="BEACON01", dist_cm=-1)
                    emit(event="dropoff_b2", group=False, removed=1, remaining=2)
                    send.assert_called_with("CMD:SET_TALLY:0:2:0:1")
                    self.assertEqual(app.get("/api/state").json()["total_commuters"], 2)
                    self.assertEqual(ride(), {"status": "PINNED", "beacon_id": "BEACON02"})
                    emit(event="dropoff_b2", removed=2, remaining=0)
                    send.assert_called_with("CMD:SET_TALLY:0:0:0:0")
                    self.assertEqual(app.get("/api/state").json()["total_commuters"], 0)
                    records = app.get("/api/history").json()
                    self.assertEqual(sum(r["passenger_type"] == "PHONELESS_BUTTON" for r in records), 2)
                    self.assertEqual(len(records), 3)
                    self.assertTrue(all(r["verification_type"] == "PHYSICAL_BUTTON_CONFIRMED" for r in records))
                    self.assertEqual(ride(), {"status": "ALREADY_COMPLETED", "trip": records[0]})
                    send.reset_mock()
                    self.assertEqual(pin("BEACON01"), ride())
                    send.assert_not_called()
                    self.assertEqual(app.get("/api/state").json()["total_commuters"], 0)
                    self.assertEqual(app.get("/api/driver").json()["recorded_dropoffs"], 3)
                    self.assertEqual(app.post("/api/passenger/dropoff", json={
                        "session_id": "phone", "qr_code": "LK-PUJ-CEB1024-EXIT"
                    }).json()["status"], "ALREADY_COMPLETED")
                    server.last_range["b2"] -= 2
                    self.assertEqual(app.get("/api/state").json()["state"]["b2_raw_cm"], -1)
                    message = ws.receive_json()
                    self.assertEqual(message["type"], "telemetry")
                    self.assertIn("telemetry_source", message["state"])
                    self.assertIn("recorded_dropoffs", message["driver"])

                    self.assertEqual(app.get("/api/state").json()["state"]["telemetry_source"], "unavailable")
                    emit(beacon="BEACON01", dist_cm=8, simulated=True)
                    self.assertEqual(app.get("/api/state").json()["state"]["telemetry_source"], "simulated")
                    emit(ack="sim_dist")
                    emit(beacon="BEACON01", dist_cm=8)
                    self.assertEqual(app.get("/api/state").json()["state"]["telemetry_source"], "simulated")
                    emit(ack="sim_stop")
                    self.assertEqual(app.get("/api/state").json()["state"]["telemetry_source"], "unavailable")
                    emit(beacon="BEACON01", dist_cm=8)
                    emit(beacon="BEACON02", dist_cm=9)
                    self.assertEqual(app.get("/api/state").json()["state"]["telemetry_source"], "device")
                    emit(event="button_passenger", beacon="BEACON01")
                    app.post("/api/pin", json={"session_id": "second-phone", "beacon_id": "BEACON02"})
                    second_placard_scan = {
                        "session_id": "second-phone", "qr_code": "LK-PUJ-CEB1024-EXIT"
                    }
                    ambiguous_exit = app.post("/api/passenger/dropoff", json=second_placard_scan).json()
                    self.assertEqual(ambiguous_exit["status"], "EARLY_ALIGHTING_CONFIRMATION")
                    self.assertEqual(ambiguous_exit["current_location"], "IN_TRANSIT")
                    self.assertEqual(app.get("/api/state").json()["total_commuters"], 2)

                    emit(beacon="BEACON01", dist_cm=-1)
                    second_exit = app.post("/api/passenger/dropoff", json=second_placard_scan).json()
                    self.assertEqual(second_exit["status"], "DROP_OFF_SUCCESS")
                    self.assertEqual(second_exit["trip"]["exit_beacon_id"], "BEACON02")
                    self.assertEqual(second_exit["trip"]["uwb_distance_m"], 0.09)
                    send.assert_called_with("CMD:SET_TALLY:1:0:1:0")

                    emit(beacon="BEACON02", dist_cm=-1)
                    emit(beacon="BEACON01", dist_cm=8)
                    emit(event="dropoff_b1", group=False, removed=1, remaining=0)
                    app.post("/api/pin", json={"session_id": "third-phone", "beacon_id": "BEACON01"})
                    emit(beacon="BEACON01", dist_cm=8)
                    emit(event="dropoff_b1", group=True, removed=1, remaining=0)
                    self.assertEqual(app.get("/api/state").json()["total_commuters"], 0)
                    last_record = app.get("/api/history").json()[0]
                    self.assertEqual(last_record["session_id"], "third-phone")
                    self.assertEqual(last_record["verification_type"], "PHYSICAL_BUTTON_CONFIRMED")

                    app.post("/api/pin", json={"session_id": "fourth-phone", "beacon_id": "BEACON01"})
                    emit(beacon="BEACON01", dist_cm=8)
                    emit(beacon="BEACON02", dist_cm=9)
                    confirmed_exit = app.post("/api/passenger/dropoff", json={
                        "session_id": "fourth-phone", "qr_code": "LK-PUJ-CEB1024-EXIT", "force_early": True
                    }).json()
                    self.assertEqual(confirmed_exit["status"], "DROP_OFF_SUCCESS")
                    self.assertTrue(confirmed_exit["trip"]["early_exit"])
                    self.assertIsNone(confirmed_exit["trip"]["exit_beacon_id"])
