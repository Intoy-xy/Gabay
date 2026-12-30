"""Driver rewards checks with isolated files and no attached hardware."""

import json
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "processor"))

import tally_manager
from tally_manager import TallyManager


EXIT_QR = "LK-PUJ-CEB1024-EXIT"
CASH_OUT_QR = "LK-GABAY-DEMO-CASH-OUT-V1"


class DriverRewardsTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.paths = {name: Path(temp.name, name + ".json")
                      for name in ("ACTIVE_FILE", "HISTORY_FILE", "DRIVER_FILE")}
        files = patch.multiple(tally_manager, **{name: str(path) for name, path in self.paths.items()})
        files.start()
        self.addCleanup(files.stop)
        self.legacy_driver = {"name": "Demo Driver", "quota_completed": 3,
                              "total_earnings_php": 60.0, "reward_points": 25}
        self.legacy_trip = {"trip_id": "LK-TRIP-OLD", "driver_reward_php": 20.0}
        self.paths["DRIVER_FILE"].write_text(json.dumps(self.legacy_driver), encoding="utf-8")
        self.paths["HISTORY_FILE"].write_text(json.dumps([self.legacy_trip]), encoding="utf-8")
        self.tally = TallyManager()

    def qr_exit(self, session_id, qr_code=EXIT_QR, stop="BEACON01"):
        return self.tally.process_exit_dropoff(session_id, qr_code, 0.42, stop)

    def test_current_route_applies_to_existing_driver_and_new_trips(self):
        route = self.tally.config["route"]
        self.assertEqual(route["code"], "17B")
        expected = f"17B {route['name']}"
        self.assertEqual(self.tally.get_driver_profile()["route"], expected)
        self.tally.pin_destination("current-route", "BEACON01")
        self.assertEqual(self.qr_exit("current-route")["trip"]["route"], expected)
        self.assertEqual(TallyManager().get_commute_history()[-1], self.legacy_trip)

    def test_points_are_awarded_once_for_each_recorded_qr_and_physical_exit(self):
        self.tally.pin_destination("app", "BEACON01")
        self.tally.pin_destination("device", "BEACON02", is_app=False)
        self.assertEqual(self.qr_exit("app", qr_code=CASH_OUT_QR)["status"], "INVALID_QR")
        self.assertEqual(self.qr_exit("app", stop="BEACON02")["status"], "EARLY_ALIGHTING_CONFIRMATION")
        self.assertEqual(self.tally.get_driver_profile()["reward_points"], 25)

        app_exit = self.qr_exit("app")
        device_exit = self.tally.manual_dropoff("BEACON02", -1)
        self.assertEqual(app_exit["status"], "DROP_OFF_SUCCESS")
        self.assertEqual(device_exit["status"], "DROP_OFF_SUCCESS")
        self.assertEqual(app_exit["trip"].get("driver_reward_points"), 2)
        self.assertEqual(device_exit["trip"].get("driver_reward_points"), 2)
        self.assertEqual(app_exit["trip"]["driver_reward_php"], 2)
        self.assertEqual(device_exit["trip"]["driver_reward_php"], 2)
        self.assertEqual(self.qr_exit("app")["status"], "ALREADY_COMPLETED")
        self.assertEqual(self.tally.manual_dropoff("BEACON02", -1)["status"], "NO_ACTIVE_TRIP")

        reopened = TallyManager()
        self.assertEqual(reopened.get_commute_history()[-1], self.legacy_trip)
        profile = reopened.get_driver_profile()
        self.assertEqual(profile["name"], self.legacy_driver["name"])
        self.assertEqual(profile["quota_completed"], 5)
        self.assertEqual(profile["total_earnings_php"], 64.0)
        self.assertEqual(profile["reward_points"], 29)
        balance = reopened.get_driver_balance()
        self.assertEqual((balance["points"], balance["peso_equivalent"]), (29, 29))
        self.assertEqual([entry["type"] for entry in balance["history"]], ["earned", "earned"])
        self.assertEqual([entry["points"] for entry in balance["history"]], [2, 2])
        self.assertEqual(len({entry["id"] for entry in balance["history"]}), 2)
        for entry in balance["history"]:
            self.assertIsNotNone(datetime.fromisoformat(entry["timestamp"]).utcoffset())

    def test_cash_out_requires_exact_qr_and_whole_points_within_balance(self):
        for qr_code in (EXIT_QR, CASH_OUT_QR.lower(), CASH_OUT_QR + " ", None):
            with self.subTest(qr_code=qr_code):
                self.assertEqual(self.tally.cash_out("request", 20, qr_code)["status"], "INVALID_QR")
        for points in (19, 0, -20, 20.0, "20", True, None):
            with self.subTest(points=points):
                self.assertEqual(self.tally.cash_out("request", points, CASH_OUT_QR)["status"],
                                 "INVALID_AMOUNT")
        self.assertEqual(self.tally.cash_out("request", 26, CASH_OUT_QR)["status"], "INSUFFICIENT_POINTS")
        self.assertEqual(self.tally.get_driver_balance(),
                         {"points": 25, "peso_equivalent": 25, "history": []})
        self.assertEqual(self.tally.cash_out("request", 25, CASH_OUT_QR)["balance"]["points"], 0)

    def test_successful_cash_out_is_persisted_and_request_can_be_retried(self):
        withdrawal = self.tally.cash_out("request", 20, CASH_OUT_QR)
        self.assertEqual(withdrawal["status"], "CASH_OUT_SUCCESS")
        entry = withdrawal["transaction"]
        self.assertEqual((entry["type"], entry["points"], entry["peso_amount"]), ("cash_out", 20, 20))
        self.assertIsNotNone(datetime.fromisoformat(entry["timestamp"]).utcoffset())

        reopened = TallyManager()
        self.assertEqual(reopened.cash_out("request", 20, CASH_OUT_QR), withdrawal)
        self.assertEqual(reopened.cash_out("request", 21, CASH_OUT_QR)["status"], "REQUEST_CONFLICT")
        self.assertEqual(reopened.get_driver_balance(),
                         {"points": 5, "peso_equivalent": 5, "history": [entry]})
        self.assertEqual(reopened.get_driver_profile()["total_earnings_php"], 60.0)

    def test_parallel_cash_out_requests_cannot_spend_the_same_points(self):
        from fastapi.testclient import TestClient
        import server

        client = TestClient(server.app)
        url = "/api/driver/cashout"

        def withdraw(request_id, points):
            return client.post(url, json={"request_id": request_id, "points": points,
                                          "qr_code": CASH_OUT_QR})

        with patch.object(server, "tally_mgr", self.tally):
            self.assertEqual(client.get("/api/driver/balance").json(),
                             {"points": 25, "peso_equivalent": 25, "history": []})
            for invalid in (20.0, "20", True, None):
                response = withdraw("invalid", invalid)
                self.assertEqual(response.status_code, 200)
                self.assertEqual(response.json()["status"], "INVALID_AMOUNT")
            with ThreadPoolExecutor(max_workers=2) as pool:
                requests = [pool.submit(withdraw, request_id, 20)
                            for request_id in ("request-1", "request-2")]
            results = [request.result().json()["status"] for request in requests]
            self.assertEqual(client.get("/api/driver/balance").json()["points"], 5)
        self.assertCountEqual(results, ["CASH_OUT_SUCCESS", "INSUFFICIENT_POINTS"])
        self.assertEqual(TallyManager().get_driver_balance()["points"], 5)

    def test_overlapping_qr_and_physical_exit_award_points_once(self):
        self.tally.pin_destination("app", "BEACON01")
        with ThreadPoolExecutor(max_workers=2) as pool:
            qr = pool.submit(self.qr_exit, "app")
            physical = pool.submit(self.tally.manual_dropoff, "BEACON01", 0.42, allow_app=True)
        outcomes = (qr.result()["status"], physical.result()["status"])
        self.assertEqual(outcomes.count("DROP_OFF_SUCCESS"), 1)
        self.assertEqual(TallyManager().get_driver_profile()["reward_points"], 27)

    def test_interrupted_drop_off_save_is_recovered_once(self):
        from fastapi.testclient import TestClient
        import server

        self.tally.pin_destination("app", "BEACON01")
        replace = tally_manager.os.replace
        active_path = self.paths["ACTIVE_FILE"]

        def fail_active_write(source, destination):
            if Path(destination) == active_path:
                raise OSError("simulated interruption")
            return replace(source, destination)

        client = TestClient(server.app, raise_server_exceptions=False)
        with (
            patch.object(server, "tally_mgr", self.tally),
            patch.object(server, "live_state", server.live_state.copy()),
            patch.object(server.serial_mgr, "send_command") as send,
            patch.object(tally_manager.os, "replace", side_effect=fail_active_write),
            self.assertLogs(tally_manager.__name__, "WARNING"),
        ):
            response = client.post("/api/passenger/dropoff", json={
                "session_id": "app", "qr_code": EXIT_QR, "force_early": True,
            })
            self.assertEqual(response.status_code, 200)
            self.assertEqual(response.json()["status"], "DROP_OFF_SUCCESS")
            send.assert_called_once_with("CMD:SET_TALLY:0:0:0:0")

        self.assertIn("app", json.loads(active_path.read_text(encoding="utf-8")))
        partial_driver = json.loads(self.paths["DRIVER_FILE"].read_text(encoding="utf-8"))
        self.assertEqual(partial_driver["reward_points"], 27)

        self.tally = TallyManager()
        self.assertEqual(self.qr_exit("app")["status"], "ALREADY_COMPLETED")
        self.assertEqual(self.tally.tally_b1, 0)
        self.assertEqual(len(self.tally.get_commute_history()), 2)
        self.assertEqual(self.tally.get_driver_balance()["points"], 27)
        self.assertEqual(len(self.tally.get_driver_balance()["history"]), 1)


if __name__ == "__main__":
    unittest.main()
