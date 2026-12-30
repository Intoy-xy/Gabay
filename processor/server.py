"""
Gabay - Central Laptop Processor & Web Server
Provides FastAPI REST APIs, real-time WebSockets, UWB Kalman filtering,
and static hosting for the Driver and Passenger mobile web applications.
"""

import asyncio
import json
import os
import time
from contextlib import asynccontextmanager, suppress
from uuid import uuid4
from typing import Any, Set
from fastapi import FastAPI, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, JSONResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel

from positioning import DistanceKalmanFilter, ProximityClassifier
from tally_manager import TallyManager
from serial_manager import SerialManager
from ble_bridge import Bridge


@asynccontextmanager
async def lifespan(app: FastAPI):
    loop = asyncio.get_running_loop()
    serial_mgr.on_telemetry = lambda data: loop.call_soon_threadsafe(handle_serial_telemetry, data)
    serial_mgr.on_event = lambda data: loop.call_soon_threadsafe(handle_serial_event, data)
    serial_mgr.start()
    app.state.telemetry_task = asyncio.create_task(broadcast_telemetry_loop())
    try:
        yield
    finally:
        app.state.telemetry_task.cancel()
        with suppress(asyncio.CancelledError):
            await app.state.telemetry_task
        serial_mgr.stop()


# The browser uses the local origin. Native clients reach the server via the BLE bridge.
app = FastAPI(lifespan=lifespan, title="Gabay Transit Platform", version="1.0.0")

# Paths
BASE_DIR = os.path.dirname(os.path.dirname(__file__))
WEBAPP_DIR = os.path.join(BASE_DIR, "webapp")

# Engines
tally_mgr = TallyManager()
kf_b1 = DistanceKalmanFilter()
kf_b2 = DistanceKalmanFilter()
proximity = tally_mgr.config["proximity_cm"]
proximity_classifier = ProximityClassifier(
    app_min=proximity["approaching_min"], app_max=proximity["approaching_max"],
    arr_min=proximity["arrived_min"], arr_max=proximity["arrived_max"],
)

# Current Live State
live_state = {
    "b1_raw_cm": -1,
    "b1_filtered_cm": -1,
    "b1_dist_m": -1.0,
    "b1_proximity": "OUT_OF_RANGE",
    "b2_raw_cm": -1,
    "b2_filtered_cm": -1,
    "b2_dist_m": -1.0,
    "b2_proximity": "OUT_OF_RANGE",
    "tally_b1": 0,
    "tally_b2": 0,
    "telemetry_source": "unavailable",
    "active_stop": "IN_TRANSIT",
    "phone_connected": False
}

# Connected WebSockets
connected_clients: Set[WebSocket] = set()

last_range = {"b1": 0.0, "b2": 0.0}
last_range_source = "unavailable"
device_simulating = False
RANGE_TIMEOUT_S = 1.5

def refresh_state():
    now = time.monotonic()
    has_fresh_range = False
    for key in last_range:
        if last_range[key] and now - last_range[key] <= RANGE_TIMEOUT_S:
            has_fresh_range = True
        else:
            live_state.update({f"{key}_raw_cm": -1, f"{key}_filtered_cm": -1,
                               f"{key}_dist_m": -1, f"{key}_proximity": "OUT_OF_RANGE"})
    live_state["telemetry_source"] = last_range_source if has_fresh_range else "unavailable"
    live_state["tally_b1"] = tally_mgr.tally_b1
    live_state["tally_b2"] = tally_mgr.tally_b2
    live_state["active_stop"] = "IN_TRANSIT"
    for key, beacon in (("b1", "BEACON01"), ("b2", "BEACON02")):
        if live_state[f"tally_{key}"] and live_state[f"{key}_proximity"] == "ARRIVED":
            live_state["active_stop"] = beacon
            break

def update_device_simulation(simulating: bool):
    global device_simulating
    if device_simulating != simulating:
        device_simulating = simulating
        last_range.update(b1=0.0, b2=0.0)

def handle_serial_telemetry(data: dict):
    global last_range_source
    if "heartbeat" in data and "sim" in data:
        update_device_simulation(data["sim"])
    beacon = data.get("beacon")
    if beacon in ("BEACON01", "BEACON02"):
        key, kf = ("b1", kf_b1) if beacon == "BEACON01" else ("b2", kf_b2)
        raw = data["dist_cm"]
        filtered = data.get("filtered_cm")
        dist = raw if filtered is None else filtered
        if dist > 0:
            source = "simulated" if data.get("simulated") or device_simulating else "device"
            if source != last_range_source:
                last_range.update(b1=0.0, b2=0.0)
                last_range_source = source
            now = time.monotonic()
            if not last_range[key] or now - last_range[key] > RANGE_TIMEOUT_S:
                kf.x = None
            last_range[key] = now
            zone = proximity_classifier.classify(dist)
            if data.get("arrived") is True:
                zone = "ARRIVED"
            elif data.get("arrived") is False and zone == "ARRIVED":
                zone = "APPROACHING"
            live_state.update({
                f"{key}_raw_cm": raw,
                f"{key}_filtered_cm": kf.update(dist) if filtered is None else filtered,
                f"{key}_dist_m": dist / 100,
                f"{key}_proximity": zone,
            })
        else:
            last_range[key] = 0
    refresh_state()

def sync_device():
    phone_free_b1, phone_free_b2 = tally_mgr.phone_free_counts()
    serial_mgr.send_command(
        f"CMD:SET_TALLY:{tally_mgr.tally_b1}:{tally_mgr.tally_b2}:"
        f"{phone_free_b1}:{phone_free_b2}"
    )

def handle_serial_event(data: dict):
    if "ble_link" in data:
        asyncio.create_task(handle_ble(data["ble_link"], data["packet"]))
        return
    evt = data.get("event", "")
    ack = data.get("ack")
    if ack in ("sim_dist", "sim_stop", "reset"):
        update_device_simulation(ack == "sim_dist")
    if data.get("status") == "ready":
        if "fw_ver" in data:
            update_device_simulation(False)
        sync_device()
        bridge.reset()
        update_phone(force=True)
    elif evt == "button_passenger":
        tally_mgr.pin_destination(f"button_{uuid4().hex}", data["beacon"], is_app=False)
        sync_device()
    elif evt == "button_dropoff":
        stop = data.get("beacon")
        if stop in ("BEACON01", "BEACON02"):
            tally_mgr.manual_dropoff(stop, -1)
        sync_device()
    elif evt in ("dropoff_b1", "dropoff_b2"):
        key = evt[-2:]
        refresh_state()
        arrived = [beacon for beacon in last_range if live_state[f"{beacon}_proximity"] == "ARRIVED"]
        removed = data.get("removed", 1)
        if (arrived == [key] and type(removed) is int and removed > 0 and
                isinstance(data.get("group", False), bool)):
            group = data.get("group", removed > 1)
            stop = "BEACON01" if key == "b1" else "BEACON02"
            for _ in range(removed if group else 1):
                result = tally_mgr.manual_dropoff(stop, live_state[f"{key}_dist_m"], allow_app=group)
                if result["status"] != "DROP_OFF_SUCCESS":
                    break
        sync_device()
    elif evt in ("dropoff_manual", "dropoff_ignored"):
        sync_device()
    refresh_state()

serial_mgr = SerialManager(port=os.environ.get("LAKBAY_PORT", "COM3"),
                           fixed_port=os.environ.get("LAKBAY_PORT"))

async def broadcast_telemetry_loop():
    """Streams live state to connected browser sessions at ~10 Hz."""
    last_broadcast = 0
    while True:
        refresh_state()
        now = time.monotonic()
        if bridge.links:
            bridge.check_completed(tally_mgr.active_sessions)
            if now - last_broadcast >= 0.35:
                bridge.send(0, range_packet())
                last_broadcast = now
        if connected_clients:
            payload = json.dumps({
                "type": "telemetry",
                "state": live_state,
                "driver": tally_mgr.get_driver_profile(),
                "total_commuters": tally_mgr.tally_b1 + tally_mgr.tally_b2
            })
            dead_clients = set()
            for ws in list(connected_clients):
                try:
                    await ws.send_text(payload)
                except Exception:
                    dead_clients.add(ws)
            for dc in dead_clients:
                connected_clients.discard(dc)
        await asyncio.sleep(0.1)

# API Request Models
class PinRequest(BaseModel):
    session_id: str
    beacon_id: str

class DropoffRequest(BaseModel):
    session_id: str
    qr_code: str
    force_early: bool = False

class CashOutRequest(BaseModel):
    # Preserve JSON types so wallet validation can reject coerced values.
    request_id: Any = None
    points: Any = None
    qr_code: Any = None

# REST API Endpoints
@app.get("/api/state")
async def get_state():
    refresh_state()
    return {
        "state": live_state,
        "driver": tally_mgr.get_driver_profile(),
        "total_commuters": tally_mgr.tally_b1 + tally_mgr.tally_b2
    }

@app.post("/api/pin")
async def pin_location(req: PinRequest):
    res = tally_mgr.pin_destination(req.session_id, req.beacon_id, is_app=True)
    if res.get("status") != "PINNED" or res.get("already_pinned"):
        return res
    refresh_state()
    sync_device()
    return res

@app.get("/api/passenger/ride")
async def get_passenger_ride(session_id: str):
    return tally_mgr.get_passenger_ride(session_id)

@app.post("/api/passenger/dropoff")
async def passenger_dropoff(req: DropoffRequest):
    refresh_state()
    session = tally_mgr.active_sessions.get(req.session_id, {})
    target_beacon = session.get("beacon_id")
    keys = {"BEACON01": "b1", "BEACON02": "b2"}
    target_key = keys.get(target_beacon)
    arrived_stops = [beacon for beacon, key in keys.items()
                     if live_state[f"{key}_proximity"] == "ARRIVED"]
    current_stop = arrived_stops[0] if len(arrived_stops) == 1 else "IN_TRANSIT"
    distance_key = keys.get(current_stop, target_key)
    curr_dist = live_state[f"{distance_key}_dist_m"] if distance_key else -1

    res = tally_mgr.process_exit_dropoff(
        session_id=req.session_id,
        qr_code_scanned=req.qr_code,
        current_dist_m=curr_dist,
        current_stop=current_stop,
        force_early=req.force_early
    )
    if res.get("status") == "DROP_OFF_SUCCESS":
        sync_device()
        refresh_state()
    return res

@app.get("/api/driver")
def get_driver():
    return tally_mgr.get_driver_profile()

@app.get("/api/driver/balance")
def get_driver_balance():
    return tally_mgr.get_driver_balance()

@app.post("/api/driver/cashout")
async def driver_cash_out(req: CashOutRequest):
    return tally_mgr.cash_out(req.request_id, req.points, req.qr_code)

@app.post("/api/driver/end_quota")
async def end_quota():
    return {"status": "SHIFT_ENDED", "summary": tally_mgr.end_shift()}

@app.get("/api/history")
def get_history():
    return tally_mgr.get_commute_history()

def range_packet():
    profile = tally_mgr.get_driver_profile()
    packet = {"type": "range", "source": live_state["telemetry_source"],
              "name": str(profile.get("name", ""))[:40], "points": profile.get("reward_points", 0),
              "recorded": profile["recorded_dropoffs"]}
    for index in (1, 2):
        key = f"b{index}"
        cm = round(live_state[key + "_dist_m"] * 100)
        zone = live_state[key + "_proximity"]
        packet[key] = cm if cm > 0 else -1
        packet[f"a{index}"] = zone == "ARRIVED" and 1 <= cm <= 10 and packet["source"] == "device"
        packet[f"z{index}"] = zone
        packet[f"t{index}"] = live_state["tally_" + key]
    return packet


async def phone_api(path, body):
    # Explicitly expose the operations in the app. Commands never reach a shell or URL.
    if path == "/api/state":
        refresh_state()
        return range_packet()
    if path == "/api/pin":
        return await pin_location(PinRequest(**body))
    if path == "/api/passenger/ride":
        return await get_passenger_ride(body["session_id"])
    if path == "/api/passenger/dropoff":
        return await passenger_dropoff(DropoffRequest(**body))
    if path == "/api/driver/balance":
        return get_driver_balance()
    if path == "/api/driver/cashout":
        return await driver_cash_out(CashOutRequest(**body))
    if path == "/api/history":
        fields = ("trip_id", "destination", "timestamp", "exit_beacon_id", "early_exit",
                  "dropoff_time", "vehicle_plate", "uwb_distance_m", "verification_type",
                  "driver_reward_points")
        return [{key: trip.get(key) for key in fields} for trip in get_history()]
    raise ValueError("Unknown action")


bridge = Bridge(lambda line: serial_mgr.send_command(line), phone_api)


def update_phone(force=False):
    present = bool(bridge.links or connected_clients)
    if force or present != live_state["phone_connected"]:
        live_state["phone_connected"] = present
        serial_mgr.send_command(f"CMD:PHONE:{int(present)}")


async def handle_ble(link, packet):
    await bridge.receive(link, packet)
    update_phone()


# WebSocket Endpoint
@app.websocket("/ws")
async def websocket_endpoint(websocket: WebSocket):
    await websocket.accept()
    connected_clients.add(websocket)
    update_phone()

    try:
        while True:
            data = await websocket.receive_text()
            try:
                msg = json.loads(data)
                if msg.get("cmd") == "ping":
                    await websocket.send_text(json.dumps({"type": "pong"}))
            except Exception:
                pass
    except WebSocketDisconnect:
        pass
    finally:
        connected_clients.discard(websocket)
        update_phone()

# Static Web App
@app.get("/")
def serve_index():
    return FileResponse(os.path.join(WEBAPP_DIR, "index.html"))

app.mount("/", StaticFiles(directory=WEBAPP_DIR), name="static")

if __name__ == "__main__":
    import uvicorn
    print("\n==========================================================")
    print("  Gabay - Laptop Processor & Fleet Web Server     ")
    print("  Dashboard: http://127.0.0.1:8000")
    if os.environ.get("LAKBAY_SIMULATE") == "1":
        print("  Demo mode: simulated beacons, serial connection disabled.")
    else:
        print("  Open Gabay near the Bluetooth ESP32 with USB connected.")
    uvicorn.run(app, host="127.0.0.1", port=8000, reload=False)
