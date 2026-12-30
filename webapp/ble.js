"use strict";

// The ESP32 reassembles a single request line from each phone. Replies for large
// histories advance one page at a time so they cannot fill its notification queue.
class GabayRadio {
  constructor(plugin, onStatus, onReading, onCompleted) {
    this.plugin = plugin;
    this.onStatus = onStatus;
    this.onReading = onReading;
    this.onCompleted = onCompleted;
    this.status = "scanning";
    this.sequence = 0;
    this.pending = new Map();
    this.observing = false;
    this.started = false;
    this.tracking = null;
  }

  async start() {
    try {
      if (!this.plugin) throw new Error("Bluetooth plugin missing");
      if (!this.observing) {
        await this.plugin.addListener("connection", event => this.update(event.status));
        await this.plugin.addListener("packet", event => this.receive(event.message));
        this.observing = true;
      }
      this.started = true;
      const result = await this.plugin.start();
      if (result?.status && result.status !== this.status) this.update(result.status);
    } catch {
      this.update("unsupported");
    }
  }

  update(status) {
    this.status = status;
    if (status !== "connected") {
      for (const call of this.pending.values()) call.fail("Bluetooth interrupted");
    }
    this.onStatus(status);
  }

  track(beacon, name, sessionId) {
    if (!this.started) return;
    const key = beacon + sessionId;
    if (this.tracking === key) return;
    this.tracking = key;
    void this.plugin.trackRide({ beacon, name, sessionId }).catch(() => {
      if (this.tracking === key) this.tracking = null;
    });
  }

  receive(message) {
    let packet;
    try { packet = JSON.parse(message); } catch { return; }
    if (packet?.type === "range") return this.onReading(packet);
    if (packet?.type === "completed") return this.onCompleted(packet.session_id);
    const call = this.pending.get(packet?.id);
    if (!call) return;
    if (packet.error) return call.fail(packet.error);
    if (packet.chunk === undefined) return call.finish(packet.data);
    if (packet.part !== call.next || typeof packet.chunk !== "string") return call.fail("Missing page");
    try {
      // The server JSON-escapes Unicode before splitting, so every byte is ASCII.
      call.text += atob(packet.chunk);
      call.next++;
      if (packet.more) call.send({id: packet.id, next: call.next});
      else call.finish(JSON.parse(call.text));
    } catch {
      call.fail("Invalid page");
    }
  }

  request(path, body) {
    if (this.status !== "connected") return Promise.reject(new Error("Searching for Gabay"));
    const id = ++this.sequence;
    return new Promise((resolve, reject) => {
      let timeout;
      const clear = () => {
        clearTimeout(timeout);
        this.pending.delete(id);
      };
      const call = {
        text: "", next: 0,
        finish: data => { clear(); resolve(data); },
        fail: reason => { clear(); reject(new Error(reason)); },
        send: packet => {
          clearTimeout(timeout);
          timeout = setTimeout(() => call.fail("No Bluetooth response"), 7000);
          void this.plugin.send({message: JSON.stringify(packet)}).catch(() => call.fail("Write failed"));
        }
      };
      this.pending.set(id, call);
      call.send({id, path, body});
    });
  }
}

function vehicleReading(packet) {
  if (packet?.type !== "range") throw new Error("Invalid Bluetooth telemetry");
  const state = {telemetry_source: packet.source};
  for (const i of [1, 2]) {
    const cm = packet["b" + i];
    const key = "b" + i;
    state[key + "_dist_m"] = Number.isInteger(cm) && cm > 0 ? cm / 100 : -1;
    state[key + "_proximity"] = packet["z" + i];
    state["tally_" + key] = packet["t" + i];
    if (packet.source === "device" && state[key + "_proximity"] === "ARRIVED" && packet["a" + i] !== true) {
      state[key + "_proximity"] = "APPROACHING";
    }
  }
  return {state, driver: {name: packet.name, reward_points: packet.points, recorded_dropoffs: packet.recorded}};
}
