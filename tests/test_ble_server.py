import base64
import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "processor"))
from ble_bridge import Bridge
from serial_manager import SerialManager


class BridgeTest(unittest.IsolatedAsyncioTestCase):
    async def test_sessions_and_paging(self):
        lines = []
        async def dispatch(path, body):
            if path == "/api/history":
                return [{"name": "Señor " * 300}]
            return {"status": "PINNED"}
        bridge = Bridge(lines.append, dispatch)
        def send(link, **packet):
            return bridge.receive(link, json.dumps(packet))
        await send(1, id=1, path="/api/pin", body={"session_id": "sess_" + "a"*32})
        await send(2, id=1, path="/api/history")
        self.assertTrue(all(len(line.encode()) <= 662 for line in lines))
        def last():
            return json.loads(lines[-1].split(":",2)[2])
        part = last()
        raw = base64.b64decode(part["chunk"])
        await send(1, id=1, next=1)
        self.assertIn("error", last())
        while part["more"]:
            await send(2, id=1, next=part["part"] + 1)
            part = last()
            raw += base64.b64decode(part["chunk"])
        self.assertEqual(json.loads(raw), await dispatch("/api/history", {}))
        bridge.check_completed({})
        self.assertEqual(lines[-1].split(":")[:2], ["BLE","1"])
        self.assertEqual(last()["type"], "completed")
        await bridge.receive(1, "DISCONNECT")
        await bridge.receive(2, "DISCONNECT")
        self.assertFalse(bridge.links)

    def test_serial_envelope(self):
        events = []
        port = SerialManager(on_event=events.append)
        for bad in ["BLE:0:{}", "BLE:-2:{}", "BLE:65536:{}", "BLE:1:CMD:RESET"]:
            port._handle_incoming_line(bad)
        self.assertEqual(events, [])
        port._handle_incoming_line('BLE:33:{"id":1}')
        self.assertEqual(events, [{"ble_link":33, "packet":'{"id":1}'}])

    async def test_serial_to_real_api_and_background_completion(self):
        import os
        import tempfile
        from unittest.mock import patch
        import server
        import tally_manager
        session = "sess_" + "b" * 32
        lines = []
        with tempfile.TemporaryDirectory() as folder, patch.multiple(tally_manager, **{
            name: os.path.join(folder, name) for name in ("ACTIVE_FILE", "DRIVER_FILE", "HISTORY_FILE")
        }), patch.multiple(server, tally_mgr=None, last_range={"b1":0.0,"b2":0.0},
                           live_state=server.live_state.copy(), last_range_source="unavailable",
                           device_simulating=False), patch.object(server.serial_mgr, "send_command"):
            server.tally_mgr = tally_manager.TallyManager()
            bridge = Bridge(lines.append, server.phone_api)
            await bridge.receive(7, json.dumps({"id":10, "path":"/api/pin", "body":{
                "session_id":session, "beacon_id":"BEACON02"}}))
            self.assertEqual(json.loads(lines[-1].split(":",2)[2])["data"]["status"],"PINNED")
            self.assertEqual(bridge.rides[7],session)
            for beacon, distance in (("BEACON01", 4), ("BEACON02", 11)):
                server.handle_serial_telemetry({"beacon":beacon, "dist_cm":distance, "arrived":True})
            packet = await server.phone_api("/api/state", {})
            self.assertTrue(packet["a1"])
            self.assertFalse(packet["a2"])
            self.assertEqual(packet["t2"], 1)
            self.assertNotIn(session, json.dumps(packet))
            server.handle_serial_telemetry({"beacon":"BEACON02","dist_cm":10,"arrived":True})
            self.assertTrue(server.range_packet()["a2"])
            server.last_range["b2"] = 0
            self.assertFalse((await server.phone_api("/api/state",{}))["a2"])
            server.handle_serial_telemetry({"beacon":"BEACON02","dist_cm":5,"simulated":True,"arrived":True})
            self.assertFalse(server.range_packet()["a2"])
            bridge.reset()
            await bridge.receive(8, json.dumps({"id":2147483647,"path":"/api/passenger/ride?session_id="+session}))
            self.assertEqual(bridge.rides[8],session)
            bridge.check_completed({})
            self.assertTrue(lines[-1].startswith("BLE:8:"))
            self.assertEqual(json.loads(lines[-1].split(":",2)[2]),{"type":"completed","session_id":session})
