"""
Gabay - Positioning & Signal Processing Engine
Provides 1D Kalman Filtering, outlier rejection, and proximity classification
for REYAX RYUW122_Lite UWB measurements.
"""

import time
import numpy as np

class DistanceKalmanFilter:
    """
    1D Kalman Filter for real-time UWB distance smoothing.
    Eliminates multi-path noise and antenna reflections.
    """
    def __init__(self, process_variance=1e-3, measurement_variance=0.08):
        self.q = process_variance      # Process noise covariance
        self.r = measurement_variance  # Measurement noise covariance
        self.x = None                  # Estimated state (distance in cm)
        self.p = 1.0                   # Estimation error covariance
        self.last_update = 0.0

    def update(self, measurement: float) -> float:
        current_time = time.time()

        # Outlier rejection: invalid or negative readings
        if measurement <= 0 or measurement > 5000:
            return self.x if self.x is not None else -1.0

        if self.x is None:
            self.x = float(measurement)
            self.last_update = current_time
            return self.x

        # Measurement gating: discard impossible physical jumps (> 300cm in < 0.1s)
        dt = max(current_time - self.last_update, 1e-4)
        max_phys_jump = 350.0 * (dt / 0.1) # Max speed ~35 m/s
        if abs(measurement - self.x) > max_phys_jump:
            # Dampen sudden spike
            measurement = self.x + np.sign(measurement - self.x) * max_phys_jump * 0.4

        # Predict step
        p_pred = self.p + self.q

        # Update step
        k = p_pred / (p_pred + self.r)
        self.x = self.x + k * (measurement - self.x)
        self.p = (1.0 - k) * p_pred
        self.last_update = current_time

        return round(float(self.x), 1)

class ProximityClassifier:
    """
    Classifies distance into operational transit zones:
    - CRUISING: > 150 cm (Silent)
    - APPROACHING: above 10 cm through 150 cm
    - ARRIVED: 1 cm through 10 cm
    - OUT_OF_RANGE: -1 or stale
    """
    def __init__(self, app_min=10, app_max=150, arr_min=1, arr_max=10):
        self.app_min = app_min
        self.app_max = app_max
        self.arr_min = arr_min
        self.arr_max = arr_max

    def classify(self, dist_cm: float) -> str:
        if dist_cm is None or dist_cm <= 0:
            return "OUT_OF_RANGE"
        if dist_cm < self.arr_min:
            return "TOO_CLOSE"
        if dist_cm <= self.arr_max:
            return "ARRIVED"
        if self.app_min <= dist_cm <= self.app_max:
            return "APPROACHING"
        return "CRUISING"
