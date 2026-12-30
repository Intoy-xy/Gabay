"""
Gabay - Automated Verification Test Suite
Tests positioning engine, multi-passenger tally manager, and REST API endpoints.
"""

import os
import sys
import unittest
import tempfile
from unittest.mock import patch

# Add processor directory to path
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "processor"))

from positioning import DistanceKalmanFilter, ProximityClassifier
from tally_manager import TallyManager

class TestGabay(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        for name in ("ACTIVE_FILE", "HISTORY_FILE", "DRIVER_FILE"):
            override = patch("tally_manager." + name, os.path.join(temp.name, name))
            override.start()
            self.addCleanup(override.stop)
        self.kf = DistanceKalmanFilter()
        self.classifier = ProximityClassifier()
        self.mgr = TallyManager()

    def test_kalman_filter_smoothing(self):
        """Verify that the Kalman Filter smooths jitter while tracking distance."""
        # Feed noisy measurements around 120cm
        readings = [120, 125, 118, 122, 119, 121]
        filtered = None
        for r in readings:
            filtered = self.kf.update(r)

        self.assertIsNotNone(filtered)
        self.assertAlmostEqual(filtered, 120.0, delta=5.0)

    def test_proximity_classification(self):
        """Verify the inclusive arrival bounds and the approach range."""
        self.assertEqual(self.classifier.classify(0), "OUT_OF_RANGE")
        self.assertEqual(self.classifier.classify(1), "ARRIVED")
        self.assertEqual(self.classifier.classify(10), "ARRIVED")
        self.assertEqual(self.classifier.classify(11), "APPROACHING")
        self.assertEqual(self.classifier.classify(50), "APPROACHING")

        # Approaching zone: above 10 cm through 150 cm.
        self.assertEqual(self.classifier.classify(95), "APPROACHING")
        self.assertEqual(self.classifier.classify(145), "APPROACHING")

        # Cruising zone: > 150 cm (Silent)
        self.assertEqual(self.classifier.classify(280), "CRUISING")

        # Out of range / negative
        self.assertEqual(self.classifier.classify(-1), "OUT_OF_RANGE")

    def test_multi_passenger_tally_and_dropoff(self):
        """Verify destination pinning, quota incrementing, and exit QR drop-off."""
        initial_quota = self.mgr.driver_state.get("quota_completed", 0)

        # Pin Beacon 1 (Fuente Osmeña)
        pin_res = self.mgr.pin_destination("sess_test_1", "BEACON01")
        self.assertEqual(pin_res["status"], "PINNED")
        self.assertGreaterEqual(self.mgr.tally_b1, 1)

        # Drop-off at Beacon 1 with valid Exit QR
        drop_res = self.mgr.process_exit_dropoff(
            session_id="sess_test_1",
            qr_code_scanned="LK-PUJ-CEB1024-EXIT",
            current_dist_m=0.42,
            current_stop="BEACON01"
        )
        self.assertEqual(drop_res["status"], "DROP_OFF_SUCCESS")
        self.assertEqual(drop_res["driver_quota"], initial_quota + 1)

        # Check trip record in history
        history = self.mgr.get_commute_history()
        self.assertGreater(len(history), 0)
        latest_trip = history[0]
        self.assertEqual(latest_trip["vehicle_plate"], "CEB-1024")
        self.assertEqual(latest_trip["driver_name"], "Demo Driver")
        self.assertIn("Beacon 01", latest_trip["destination"])

    def test_early_alighting_guard(self):
        """Verify that scanning exit QR before arriving at pinned stop prompts for early alighting confirmation."""
        # Pin Beacon 2 (Lahug)
        self.mgr.pin_destination("sess_test_2", "BEACON02")

        # Try to drop off when vehicle is currently at BEACON01 (not Lahug yet)
        early_res = self.mgr.process_exit_dropoff(
            session_id="sess_test_2",
            qr_code_scanned="LK-PUJ-CEB1024-EXIT",
            current_dist_m=1.2,
            current_stop="BEACON01",
            force_early=False
        )
        self.assertEqual(early_res["status"], "EARLY_ALIGHTING_CONFIRMATION")
        self.assertEqual(early_res["current_location"], "BEACON01")

        # Now confirm early drop-off
        confirmed_res = self.mgr.process_exit_dropoff(
            session_id="sess_test_2",
            qr_code_scanned="LK-PUJ-CEB1024-EXIT",
            current_dist_m=1.2,
            current_stop="BEACON01",
            force_early=True
        )
        self.assertEqual(confirmed_res["status"], "DROP_OFF_SUCCESS")
        self.assertTrue(confirmed_res["trip"]["early_exit"])
        self.assertEqual(confirmed_res["trip"]["exit_beacon_id"], "BEACON01")

    def test_exit_requires_recorded_boarding_and_placard(self):
        initial_quota = self.mgr.driver_state.get("quota_completed", 0)
        self.mgr.pin_destination("boarded", "BEACON01")

        demo_exit = self.mgr.process_exit_dropoff("boarded", "DEMO_QUICK_SCAN", 0.4, "BEACON01")
        self.assertEqual(demo_exit["status"], "INVALID_QR")
        unboarded_exit = self.mgr.process_exit_dropoff(
            "unboarded", "LK-PUJ-CEB1024-EXIT", 0.4, "BEACON01", force_early=True
        )
        self.assertEqual(unboarded_exit["status"], "NO_ACTIVE_TRIP")
        self.assertEqual(self.mgr.tally_b1, 1)
        self.assertEqual(self.mgr.history, [])
        self.assertEqual(self.mgr.driver_state.get("quota_completed", 0), initial_quota)

if __name__ == "__main__":
    unittest.main()
