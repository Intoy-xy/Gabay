"""One private response channel per ESP32 connection, plus vehicle broadcasts."""
import base64
import json
import logging
import re
from urllib.parse import parse_qs

CHUNK = 420


def encode(value):
    return json.dumps(value, separators=(",", ":"), allow_nan=False)


class Bridge:
    def __init__(self, write, dispatch):
        self.write = write
        self.dispatch = dispatch
        self.links = set()
        self.rides = {}
        self.pending = {}

    def reset(self):
        self.links.clear()
        self.rides.clear()
        self.pending.clear()

    def send(self, link, packet):
        self.write(f"BLE:{link}:{encode(packet)}")

    def check_completed(self, sessions):
        for link, session in list(self.rides.items()):
            if session not in sessions:
                self.send(link, {"type": "completed", "session_id": session})
                del self.rides[link]

    def page(self, link, key, part):
        raw, expected = self.pending[(link, key)]
        if type(part) is not int or part != expected:
            raise ValueError("Unexpected page")
        start = part * CHUNK
        chunk = base64.b64encode(raw[start:start + CHUNK]).decode("ascii")
        more = start + CHUNK < len(raw)
        if more:
            self.pending[link, key] = (raw, part + 1)
        else:
            del self.pending[link, key]
        self.send(link, {"id": key, "part": part, "chunk": chunk, "more": more})

    async def receive(self, link, line):
        if line == "DISCONNECT":
            self.links.discard(link)
            self.rides.pop(link, None)
            for pair in list(self.pending):
                if pair[0] == link:
                    del self.pending[pair]
            return
        try:
            packet = json.loads(line)
        except (ValueError, RecursionError):
            return
        if not isinstance(packet, dict) or type(packet.get("id")) is not int:
            return
        key = packet["id"]
        if not 0 < key <= 2147483647:
            return
        try:
            if "next" in packet:
                self.page(link, key, packet["next"])
                return
            path = packet["path"]
            body = packet.get("body", {})
            if not isinstance(path, str) or not isinstance(body, dict):
                raise ValueError()
            if path.startswith("/api/passenger/ride?"):
                path, query = path.split("?", 1)
                body = {"session_id": parse_qs(query)["session_id"][0]}
            session = body.get("session_id")
            if path in ("/api/pin", "/api/passenger/ride", "/api/passenger/dropoff"):
                if not isinstance(session, str) or not re.fullmatch(r"sess_[0-9a-f]{32}", session):
                    raise ValueError()
            data = await self.dispatch(path, body)
            self.links.add(link)
            if path in ("/api/pin", "/api/passenger/ride", "/api/passenger/dropoff") and isinstance(data, dict):
                if data.get("status") == "PINNED":
                    self.rides[link] = session
                elif data.get("status") in (
                        "ALREADY_COMPLETED", "DROP_OFF_SUCCESS", "NO_ACTIVE_TRIP"):
                    if self.rides.get(link) == session:
                        self.rides.pop(link)
                    self.send(link, {"type": "completed", "session_id": session})
                if key == 2147483647:
                    # A locked iPhone only needs the private completion event.
                    return
            reply = {"id": key, "data": data}
            if len(encode(reply)) <= 640:
                self.send(link, reply)
                return
            self.pending.pop((link, key), None)
            if sum(peer == link for peer, _ in self.pending) >= 4:
                oldest = next(pair for pair in self.pending if pair[0] == link)
                del self.pending[oldest]
            self.pending[link, key] = (encode(data).encode("ascii"), 0)
            self.page(link, key, 0)
        except (TypeError, KeyError, ValueError, IndexError, RecursionError):
            self.send(link, {"id": key, "error": "Invalid Bluetooth request"})
        except Exception:
            logging.exception("Bluetooth request failed")
            self.send(link, {"id": key, "error": "Onboard server unavailable"})
