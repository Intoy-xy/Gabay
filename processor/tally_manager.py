"""
Gabay - Multi-Passenger Tally & Commute Audit Manager
Handles passenger destination pinning, exit QR code verification,
driver rewards calculation, and government audit history logging.
"""

import json
import logging
import os
import tempfile
import time
from datetime import datetime
from threading import RLock

# Keep simulated rides separate from the onboard records, including after a restart.
demo_directory = tempfile.TemporaryDirectory(prefix="gabay-") if os.getenv("LAKBAY_SIMULATE") == "1" else None
data_dir = demo_directory.name if demo_directory else os.path.dirname(__file__)

HISTORY_FILE = os.path.join(data_dir, "commute_history.json")
DRIVER_FILE = os.path.join(data_dir, "driver_state.json")
CONFIG_FILE = os.path.join(os.path.dirname(__file__), "config.json")

ACTIVE_FILE = os.path.join(data_dir, "active_sessions.json")

DROP_OFF_POINTS = 2
PESOS_PER_POINT = 1
CASH_OUT_MINIMUM = 20
CASH_OUT_QR = "LK-GABAY-DEMO-CASH-OUT-V1"
STOP_NAMES = {
    "BEACON01": "Fuente Osmeña Circle (Beacon 01)",
    "BEACON02": "JY Square / Lahug Terminal (Beacon 02)",
}
logger = logging.getLogger(__name__)

class TallyManager:
    def __init__(self):
        self._lock = RLock()
        self._dropoff_journal = os.fspath(DRIVER_FILE) + ".dropoff-pending"
        self._recover_dropoff()
        self.config = self._load_json(CONFIG_FILE, {})
        self.driver_state = self._load_json(DRIVER_FILE, {})
        route = self.config.get("route", {})
        self.driver_state["route"] = f"{route.get('code', '17B')} {route.get('name', 'Colon - Lahug')}"
        self.history = self._load_json(HISTORY_FILE, [])
        self.active_sessions = self._load_json(ACTIVE_FILE, {})
        self._count_active_sessions()

    def _count_active_sessions(self):
        self.tally_b1 = sum(session["beacon_id"] == "BEACON01"
                            for session in self.active_sessions.values())
        self.tally_b2 = len(self.active_sessions) - self.tally_b1

    def _load_json(self, path, default):
        if os.path.exists(path):
            try:
                with open(path, "r", encoding="utf-8") as f:
                    return json.load(f)
            except Exception as e:
                print(f"[ERROR] Failed loading {path}: {e}")
        return default

    @staticmethod
    def _save_json(path, data):
        temporary_path = os.fspath(path) + ".tmp"
        with open(temporary_path, "w", encoding="utf-8") as stream:
            json.dump(data, stream, indent=2)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary_path, path)

    def _recover_dropoff(self):
        try:
            with open(self._dropoff_journal, encoding="utf-8") as stream:
                pending = json.load(stream)
        except FileNotFoundError:
            return
        self._finish_dropoff(pending)

    def _finish_dropoff(self, pending):
        # Keep the journal until every legacy file has the committed snapshot.
        # Replacing snapshots again after an interruption never adds points twice.
        self._save_json(HISTORY_FILE, pending["history"])
        self._save_json(DRIVER_FILE, pending["driver_state"])
        self._save_json(ACTIVE_FILE, pending["active_sessions"])
        os.unlink(self._dropoff_journal)

    def phone_free_counts(self) -> tuple[int, int]:
        counts = {"BEACON01": 0, "BEACON02": 0}
        with self._lock:
            for session in self.active_sessions.values():
                if session.get("passenger_type") == "PHONELESS_BUTTON":
                    beacon = session.get("beacon_id")
                    if beacon in counts:
                        counts[beacon] += 1
        return counts["BEACON01"], counts["BEACON02"]

    def pin_destination(self, session_id: str, beacon_id: str, is_app=True) -> dict:
        """Commuter pins their destination stop."""
        with self._lock:
            self._recover_dropoff()
            previous = self.active_sessions.get(session_id)
            if previous and previous["beacon_id"] == beacon_id:
                return {"status": "PINNED", "beacon_id": beacon_id, "already_pinned": True}
            if previous is None:
                completed = self.get_passenger_ride(session_id)
                if completed["status"] == "ALREADY_COMPLETED":
                    return completed
            if beacon_id not in STOP_NAMES:
                return {"error": "Invalid beacon ID"}

            destination = STOP_NAMES[beacon_id]
            sessions = self.active_sessions.copy()
            sessions[session_id] = {
                "session_id": session_id,
                "beacon_id": beacon_id,
                "destination": destination,
                "board_time": previous["board_time"] if previous else datetime.now().strftime("%I:%M:%S %p"),
                "board_ts": previous["board_ts"] if previous else time.time(),
                "passenger_type": "SMARTPHONE_APP" if is_app else "PHONELESS_BUTTON"
            }
            self._save_json(ACTIVE_FILE, sessions)
            self.active_sessions = sessions
            self._count_active_sessions()
            return {
                "status": "PINNED",
                "previous_beacon": previous["beacon_id"] if previous else None,
                "beacon_id": beacon_id,
                "destination": destination,
                "tally_b1": self.tally_b1,
                "tally_b2": self.tally_b2,
                "total_commuters": self.tally_b1 + self.tally_b2
            }

    def get_passenger_ride(self, session_id: str) -> dict:
        with self._lock:
            session = self.active_sessions.get(session_id)
            if session is not None:
                return {"status": "PINNED", "beacon_id": session["beacon_id"]}
            completed = next((trip for trip in self.history if trip.get("session_id") == session_id), None)
            if completed is not None:
                return {"status": "ALREADY_COMPLETED", "trip": completed}
            return {"status": "NO_ACTIVE_TRIP"}

    def process_exit_dropoff(self, session_id: str, qr_code_scanned: str, current_dist_m: float, current_stop: str, force_early=False, physical=False) -> dict:
        """Verify a passenger exit, record the trip, and credit the driver."""
        valid_qr = self.config.get("vehicle", {}).get("exit_qr_signature", "LK-PUJ-CEB1024-EXIT")
        if qr_code_scanned != valid_qr:
            return {"status": "INVALID_QR", "message": "Invalid exit door placard QR."}

        with self._lock:
            self._recover_dropoff()
            session = self.active_sessions.get(session_id)
            if session is None:
                return self.get_passenger_ride(session_id)

            if session.get("beacon_id") != current_stop and not force_early:
                return {
                    "status": "EARLY_ALIGHTING_CONFIRMATION",
                    "pinned_destination": session.get("destination"),
                    "current_location": current_stop or "In Transit",
                    "message": "The beacon did not confirm your selected stop. Confirm only after the vehicle has stopped and you are getting off."
                }
            return self._record_dropoff(session_id, session, current_dist_m, current_stop, physical)

    def _record_dropoff(self, session_id, session, current_dist_m, current_stop, physical):
        now = datetime.now().astimezone()
        duration_sec = int(time.time() - session.get("board_ts", time.time()))
        duration_str = f"{duration_sec // 60}m {duration_sec % 60:02d}s"
        reward = DROP_OFF_POINTS * PESOS_PER_POINT
        trip_num = len(self.history) + 42
        trip_id = f"LK-TRIP-{now:%Y%m%d}-{trip_num:04d}"

        trip_record = {
            "trip_id": trip_id,
            "session_id": session_id,
            "timestamp": now.strftime("%Y-%m-%d %H:%M:%S"),
            "route": self.driver_state["route"],
            "origin": "Colon Downtown Terminal",
            "destination": session.get("destination"),
            "early_exit": not physical and session.get("beacon_id") != current_stop,
            "exit_beacon_id": current_stop if not physical and current_stop in STOP_NAMES else None,
            "passenger_type": session.get("passenger_type", "SMARTPHONE_APP"),
            "boarding_time": session.get("board_time"),
            "dropoff_time": now.strftime("%I:%M:%S %p"),
            "duration": duration_str,
            "uwb_distance_m": round(current_dist_m, 2) if current_dist_m > 0 else None,
            "fare_php": 15.00,
            "driver_reward_php": reward,
            "driver_reward_points": DROP_OFF_POINTS,
            "vehicle_plate": self.config.get("vehicle", {}).get("plate_number", "CEB-1024"),
            "vehicle_body": self.config.get("vehicle", {}).get("body_number", "Modern PUJ #08"),
            "driver_name": self.config.get("driver", {}).get("name", "Demo Driver"),
            "driver_license": self.config.get("driver", {}).get("license_no", "DEMO-ONLY"),
            "operator": self.config.get("vehicle", {}).get("operator", "Gabay Demo"),
            "verification_type": "PHYSICAL_BUTTON_CONFIRMED" if physical else "EXIT_DOOR_QR_SCAN",
            "status": "COMPLETED_AUDITED"
        }

        earned = {"id": f"earned:{trip_id}", "type": "earned", "timestamp": now.isoformat(),
                  "points": DROP_OFF_POINTS}
        driver_state = {
            **self.driver_state,
            "quota_completed": self.driver_state.get("quota_completed", 0) + 1,
            "total_earnings_php": self.driver_state.get("total_earnings_php", 0.0) + reward,
            "reward_points": self.driver_state.get("reward_points", 0) + DROP_OFF_POINTS,
            "reward_history": [earned, *self.driver_state.get("reward_history", [])],
        }
        history = [trip_record, *self.history]
        sessions = self.active_sessions.copy()
        del sessions[session_id]
        pending = {"history": history, "driver_state": driver_state, "active_sessions": sessions}

        self._save_json(self._dropoff_journal, pending)
        self.history = history
        self.driver_state = driver_state
        self.active_sessions = sessions
        self._count_active_sessions()
        try:
            self._finish_dropoff(pending)
        except OSError:
            logger.warning("Drop-off %s was committed. Pending JSON updates will be retried.",
                           trip_id, exc_info=True)

        return {
            "status": "DROP_OFF_SUCCESS",
            "trip": trip_record,
            "tally_b1": self.tally_b1,
            "tally_b2": self.tally_b2,
            "driver_quota": self.driver_state["quota_completed"],
            "driver_earnings": self.driver_state["total_earnings_php"]
        }

    def manual_dropoff(self, beacon_id: str, current_dist_m: float, *, allow_app=False) -> dict:
        """Record a physical exit, prioritizing riders registered on the onboard device."""
        with self._lock:
            self._recover_dropoff()
            riders = (r for r in self.active_sessions.values() if r["beacon_id"] == beacon_id and
                      (allow_app or r.get("passenger_type") == "PHONELESS_BUTTON"))
            rider = min(riders, key=lambda r: (r.get("passenger_type") != "PHONELESS_BUTTON", r["board_ts"]),
                        default=None)
            if rider is None:
                return {"status": "NO_ACTIVE_TRIP"}
            return self._record_dropoff(rider["session_id"], rider, current_dist_m, beacon_id, physical=True)

    def get_commute_history(self) -> list:
        with self._lock:
            return self.history

    def get_driver_profile(self) -> dict:
        with self._lock:
            profile = {**self.driver_state, "recorded_dropoffs": len(self.history)}
            profile.pop("reward_history", None)
            return profile

    def get_driver_balance(self) -> dict:
        with self._lock:
            points = self.driver_state.get("reward_points", 0)
            return {"points": points, "peso_equivalent": points * PESOS_PER_POINT,
                    "history": [event.copy() for event in self.driver_state.get("reward_history", [])]}

    def cash_out(self, request_id, points, qr_code) -> dict:
        with self._lock:
            if qr_code != CASH_OUT_QR:
                return {"status": "INVALID_QR", "balance": self.get_driver_balance()}
            if type(points) is not int or points < CASH_OUT_MINIMUM:
                return {"status": "INVALID_AMOUNT", "balance": self.get_driver_balance()}
            if not isinstance(request_id, str) or not request_id.strip():
                return {"status": "REQUEST_CONFLICT", "balance": self.get_driver_balance()}

            self._recover_dropoff()
            transaction_id = f"cash_out:{request_id}"
            reward_history = self.driver_state.get("reward_history", [])
            existing = next((event for event in reward_history if event["id"] == transaction_id), None)
            if existing is not None:
                if existing["points"] != points:
                    return {"status": "REQUEST_CONFLICT", "balance": self.get_driver_balance()}
                return {"status": "CASH_OUT_SUCCESS", "balance": self.get_driver_balance(),
                        "transaction": existing.copy()}

            available = self.driver_state.get("reward_points", 0)
            if points > available:
                return {"status": "INSUFFICIENT_POINTS", "balance": self.get_driver_balance()}

            transaction = {"id": transaction_id, "type": "cash_out",
                           "timestamp": datetime.now().astimezone().isoformat(),
                           "points": points, "peso_amount": points * PESOS_PER_POINT}
            driver_state = {**self.driver_state, "reward_points": available - points,
                            "reward_history": [transaction, *reward_history]}
            self._save_json(DRIVER_FILE, driver_state)
            self.driver_state = driver_state
            return {"status": "CASH_OUT_SUCCESS", "balance": self.get_driver_balance(),
                    "transaction": transaction.copy()}

    def end_shift(self) -> dict:
        with self._lock:
            self._recover_dropoff()
            driver_state = {**self.driver_state, "shift_status": "CONCLUDED"}
            self._save_json(DRIVER_FILE, driver_state)
            self.driver_state = driver_state
            return self.get_driver_profile()
