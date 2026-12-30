const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const { test } = require("node:test");
const vm = require("node:vm");

const source = ["ble.js","app.js"].map(file => readFileSync(join(__dirname, "../webapp", file), "utf8")).join("\n");
const vehicle = {
  state: { tally_b1: 1, tally_b2: 0, b1_dist_m: 2.2, b1_proximity: "CRUISING" }
};

function loadApp(platform = "web", launch, { camera = false, saved = new Map() } = {}) {
  const nodes = new Map();
  const calls = [];
  const scanners = [];
  const delays = new Map();
  let now = Date.now();
  let reply = vehicle;
  const events = {};
  const bluetooth = {
    addListener(name, fn) { events[name] = fn; },
    async start() { calls.push({transport:"scan"}); return {status:"connected"}; },
    async trackRide(details) { calls.push({transport:"track", details}); },
    async send({message}) {
      const req = JSON.parse(message);
      calls.push({transport:"ble", req});
      const data = req.path === "/api/state" ?
        {type:"range",source:"device",b1:220,b2:-1,t1:1,t2:0,z1:"CRUISING"} : reply;
      events.packet({message:JSON.stringify({id:req.id,data})});
    }
  };
  function createNode(id) {
    const listeners = new Map();
    return {
      id, dataset: {}, value: "", children: [], textContent: "",
      addEventListener(name, callback) { listeners.set(name, callback); },
      emit(name) {
        const event = { preventDefault() { this.defaultPrevented = true; } };
        listeners.get(name)?.(event);
        return event;
      },
      querySelector() { return getElementById(id + "-child"); },
      append(...children) { this.children.push(...children); },
      replaceChildren() { this.children = []; this.textContent = ""; },
      focus() {},
      showModal() { this.open = true; },
      close() { this.open = false; this.emit("close"); }
    };
  }
  function getElementById(id) {
    if (!nodes.has(id)) nodes.set(id, createNode(id));
    return nodes.get(id);
  }
  class Scanner {
    constructor(reader, config) { this.reader = reader; this.config = config; scanners.push(this); }
    async start(_, __, callback) { this.decode = callback; }
    async stop() { this.stopped = true; }
    clear() {}
  }
  const context = vm.createContext({
    window: { gabayLaunch: launch, Html5Qrcode: camera ? Scanner : undefined,
      Html5QrcodeSupportedFormats: camera ? { QR_CODE: 0 } : undefined,
      Capacitor: {
      isNativePlatform: () => platform !== "web",
      getPlatform: () => platform,
      Plugins: { GabayBLE: bluetooth }
    } },
    document: {
      getElementById,
      querySelectorAll: (selector) => selector === "dialog" ?
        ["modal-driver-balance", "modal-dropoff", "modal-settings"].map(getElementById) : [],
      createElement: createNode,
      addEventListener() {}
    },
    localStorage: {
      getItem: (key) => saved.get(key),
      setItem: (key, value) => saved.set(key, value),
      removeItem: (key) => saved.delete(key)
    },
    location: new URL("http://jeepney.local:8000"),
    fetch: async (url, options) => {
      calls.push({ transport: "fetch", url, options });
      const body = typeof reply === "function" ? await reply(url, options) : reply;
      return { ok: true, json: async () => body };
    },
    WebSocket: class {
      constructor(url) { calls.push({ transport: "socket", url: String(url) }); }
      addEventListener() {}
      close() { calls.push({ transport: "socket-closed" }); }
    },
    AbortController, URL, atob, crypto: globalThis.crypto,
    Date: class extends Date { static now() { return now; } },
    navigator: camera ? { mediaDevices: { getUserMedia() {} } } : {}, console,
    setTimeout(callback, duration) {
      if (duration > 1000) return setTimeout(callback, duration);
      const id = Symbol("timeout");
      delays.set(id, { callback, next: now + duration });
      return id;
    },
    clearTimeout(id) {
      if (typeof id === "symbol") delays.delete(id);
      else clearTimeout(id);
    },
    setInterval() {}
  });
  vm.runInContext(source, context);
  return {
    run: (code) => vm.runInContext(code, context),
    element: getElementById, calls, saved, scanners, delays,
    advance(ms) {
      const until = now + ms;
      while (delays.size) {
        const next = Math.min(...Array.from(delays.values(), timer => timer.next));
        if (next > until) break;
        now = next;
        for (const [id, timer] of delays) {
          if (timer.next === now) {
            delays.delete(id);
            timer.callback();
          }
        }
      }
      now = until;
    },
    finishProgress() {
      this.advance(1000);
    },
    respond: (data) => { reply = data; },
    events
  };
}

for (const platform of ["ios","android"]) {
  test(platform + " connects and registers a ride over BLE alone", async () => {
    const app = loadApp(platform);
    await new Promise(setImmediate);
    assert.equal(app.run("connection"), "online");
    assert.equal(app.run("telemetry.state.b1_dist_m"), 2.2);
    app.run('selectRole("passenger"); showDialog("modal-pin")');
    app.respond({status:"PINNED",beacon_id:"BEACON02"});
    await app.run('pinStop("BEACON02")');
    const pin = app.calls.find(call => call.req?.path === "/api/pin");
    assert.equal(pin.req.body.beacon_id,"BEACON02");
    assert.equal(app.calls.filter(call => ["fetch","socket"].includes(call.transport)).length,0);
    assert.equal(app.calls.filter(call => call.transport === "track").at(-1).details.sessionId, pin.req.body.session_id);
    app.events.connection({status:"disconnected"});
    assert.equal(app.run("connection"), "offline");
    assert.equal(app.calls.filter(call => call.transport === "track").at(-1).details.beacon, "BEACON02");
    app.run('selectRole("driver")');
    assert.equal(app.calls.filter(call => call.transport === "track").at(-1).details.beacon, "");
  });
}

test("iOS waits for splash before Bluetooth scan", async () => {
  let finish;
  const launch = new Promise(resolve => { finish = resolve; });
  const app = loadApp("ios",launch);
  assert.equal(app.calls.length,0);
  finish();
  await new Promise(setImmediate);
  assert.ok(app.calls.some(call => call.transport === "scan"));
});

test("a valid cruising range is shown for passengers and drivers", () => {
  const app = loadApp();
  app.run('role = "passenger"; ride.beacon = "BEACON01";');
  app.run(`useTelemetry(${JSON.stringify(vehicle)});`);
  assert.equal(app.element("pinned-status-badge").textContent, "Outside approach range");
  assert.equal(app.element("pinned-dist-val").textContent, "2.20 m");
  app.run('selectRole("driver");');
  assert.equal(app.element("drv-dist-b1").textContent, "2.20 m · Outside approach range");
});

function passengerWithStop(platform, beacon) {
  const app = loadApp(platform);
  app.run(`
    window.Capacitor.Plugins.Haptics = {
      async vibrate({ duration }) { pulses.push(duration); },
      async notification() { pulses.push("notification"); },
      async impact() { pulses.push("impact"); }
    };
    const pulses = [];
    navigator.vibrate = pattern => pulses.push(pattern);
    role = "passenger";
    ride = { sessionId: "ride1", beacon: "${beacon}", verify: true };
    connection = "online";
    rideConfirmed = true;
  `);
  return app;
}

function sendRanges(app, cm1, cm2, extra = {}) {
  const zone = cm => cm <= 10 ? "ARRIVED" : "APPROACHING";
  const state = { tally_b1: 1, tally_b2: 1, telemetry_source: "device",
    b1_dist_m: cm1 / 100, b1_proximity: zone(cm1),
    b2_dist_m: cm2 / 100, b2_proximity: zone(cm2), ...extra };
  app.run(`useTelemetry({ state: ${JSON.stringify(state)} })`);
}

for (const platform of ["ios", "android"]) {
  test(`${platform} vibrates only for the registered stop at confirmed arrival`, () => {
    const app = passengerWithStop(platform, "BEACON02");
    sendRanges(app, 5, 140);
    sendRanges(app, 5, 11);
    sendRanges(app, 20, 10, { b2_proximity: "APPROACHING" });
    sendRanges(app, 20, 11, { b2_proximity: "ARRIVED" });
    sendRanges(app, 20, 0);
    sendRanges(app, 20, 8, { telemetry_source: "simulated" });
    assert.equal(app.run("pulses.length"), 0);

    sendRanges(app, 20, 10);
    sendRanges(app, 5, 9);
    sendRanges(app, 5, -1);
    sendRanges(app, 8, 10);
    assert.deepEqual(Array.from(app.run("pulses")), [500]);
    app.run('ride.beacon = "BEACON01"');
    sendRanges(app, 11, 5);
    assert.equal(app.run("pulses.length"), 1);
    sendRanges(app, 1, 20);
    assert.deepEqual(Array.from(app.run("pulses")), [500, 500]);
  });
}

test("arrival requires a verified passenger, a visible screen and fresh readings", () => {
  const app = passengerWithStop("android", "BEACON01");
  app.run('role = "driver"');
  sendRanges(app, 7, 100);
  app.run('role = "passenger"; rideConfirmed = false');
  sendRanges(app, 7, 100);
  app.run("rideConfirmed = true; document.hidden = true");
  sendRanges(app, 7, 100);
  app.run("document.hidden = false; telemetryAt -= 2000; render()");
  assert.equal(app.run("pulses.length"), 0);
  sendRanges(app, 7, 100);
  app.run('ride = newRide()');
  sendRanges(app, 7, 5);
  assert.equal(app.run("pulses.length"), 1);
});

for (const platform of ["ios", "android"]) {
  test(`${platform} repeats every second despite frequent readings, then stops and re-arms`, () => {
    const app = passengerWithStop(platform, "BEACON01");
    sendRanges(app, 10, 40);
    for (let i = 0; i < 9; i++) {
      app.advance(100);
      sendRanges(app, 8, 5);
    }
    app.advance(99);
    assert.equal(app.run("pulses.length"), 1);
    app.advance(1);
    assert.deepEqual(Array.from(app.run("pulses")), [500, 500]);
    app.advance(1000);
    assert.equal(app.run("pulses.length"), 3);
    sendRanges(app, 11, 4, { b1_proximity: "ARRIVED" });
    app.advance(1200);
    assert.equal(app.run("pulses.length"), 3);
    sendRanges(app, 6, 80);
    assert.equal(app.run("pulses.length"), 4);
    app.advance(3000);
    assert.equal(app.run("pulses.length"), 5, "stale readings stop further vibration");
    sendRanges(app, 5, 80);
    app.run('ride.beacon = "BEACON02"; render()');
    app.advance(1000);
    assert.equal(app.run("pulses.length"), 6);
  });
}

test("an active alert stops when the passenger leaves the screen or loses live data", () => {
  for (const change of ["document.hidden = true", "connection = 'offline'", "operationPending = true",
    "rideConfirmed = false", "telemetry.state.telemetry_source = 'simulated'"]) {
    const app = passengerWithStop("ios", "BEACON01");
    sendRanges(app, 7, 50);
    app.run(change);
    app.advance(1000);
    assert.equal(app.run("pulses.length"), 1, change);
    assert.equal(app.delays.size, 0);
  }
});

test("recovered rides ignore the previous single-alert flag and stop on checkout or role switch", () => {
  const app = passengerWithStop("ios", "BEACON01");
  app.run('ride.arrivalAlerted = ride.beacon; saveRide(); ride = loadRide()');
  sendRanges(app, 5, 80);
  assert.equal(app.run("pulses.length"), 1);
  app.run('selectRole("driver")');
  app.advance(1000);
  assert.equal(app.run("pulses.length"), 1);
  app.run('role = "passenger"; rideConfirmed = true');
  sendRanges(app, 6, 80);
  app.run("ride = newRide(); render()");
  app.advance(1000);
  assert.equal(app.run("pulses.length"), 2);
});

test("route and placards show Gabay 17B", () => {
  const page = (name) => readFileSync(join(__dirname, "../webapp", name), "utf8");
  for (const file of ["index.html", "exit_qr_placard.html", "cash_out_qr_placard.html"]) {
    const html = page(file);
    assert.match(html, /Gabay/);
    assert.doesNotMatch(html, /LakbayKalinga|06B/i);
    if (file !== "cash_out_qr_placard.html") assert.match(html, /Route 17B/);
  }
});

test("native retry uses the scanner without an address prompt", async () => {
  const app = loadApp("ios");
  await new Promise(setImmediate);
  app.element("btn-server-settings").emit("click");
  await new Promise(setImmediate);
  assert.equal(app.calls.filter(call => call.transport === "scan").length, 2);
  assert.ok(!app.element("modal-settings").open);
});

const cashoutQr = "LK-GABAY-DEMO-CASH-OUT-V1";
const earned = { id: "ride-1", type: "earned", points: 20, timestamp: "2026-12-05T12:30:00+08:00" };
const withdrawn = { id: "cashout-1", type: "cash_out", points: 20, peso_amount: 20, timestamp: "2026-12-05T13:45:00+08:00" };
const rewards = { points: 23, peso_equivalent: 23, history: [earned] };
const cashoutResult = {
  status: "CASH_OUT_SUCCESS",
  transaction: withdrawn,
  balance: { points: 3, peso_equivalent: 3, history: [withdrawn, earned] }
};
const nextTurn = () => new Promise((resolve) => setImmediate(resolve));
const posts = (app) => app.calls.filter((call) => call.url?.endsWith("/api/driver/cashout"));

async function showBalance(app) {
  app.run('selectRole("driver")');
  app.respond((url) => url.endsWith("/api/driver/balance") ? rewards : vehicle);
  app.element("btn-driver-balance").emit("click");
  await nextTurn();
}

function startCashout(app, amount) {
  app.element("btn-cashout").emit("click");
  app.element("cashout-points").value = amount;
  app.element("cashout-amount-form").emit("submit");
}

function content(node) {
  return [node.textContent, ...node.children.map(content)].filter(Boolean).join(" ");
}

test("driver cash-out requires a valid amount and scanned QR, and displays the confirmed transaction", async () => {
  const app = loadApp("web", undefined, { camera: true });
  await showBalance(app);
  assert.equal(app.element("modal-driver-balance").open, true);
  assert.equal(app.element("balance-points").textContent, "23");
  assert.match(app.element("balance-pesos").textContent, /₱\s*23/);
  assert.match(content(app.element("balance-history")), /Earned.*\+20 points/);
  assert.equal(app.element("balance-history").children[0].children[0].children[1].dateTime, earned.timestamp);

  for (const value of ["19", "20.5", "24", "2e1"]) {
    startCashout(app, value);
    assert.equal(app.scanners.length, 0);
    assert.match(app.element("balance-message").textContent, /20.*23/);
  }
  startCashout(app, "23");
  assert.equal(app.scanners[0].reader, "cashout-qr-reader");
  assert.equal(app.scanners[0].config.formatsToSupport[0], 0);
  app.scanners[0].decode(cashoutQr + " ");
  app.scanners[0].decode("LK-EXIT");
  assert.equal(app.delays.size, 0);
  assert.equal(posts(app).length, 0);
  assert.match(app.element("cashout-camera-status").textContent, /Gabay Cash-Out QR/);
  app.scanners[0].decode(cashoutQr);
  app.scanners[0].decode(cashoutQr);
  assert.equal(app.delays.size, 1);
  assert.equal(app.element("cashout-progress").hidden, false);
  assert.equal(posts(app).length, 0);
  app.element("btn-cancel-cashout").emit("click");
  app.finishProgress();
  await nextTurn();
  assert.equal(app.scanners[0].stopped, true);
  assert.equal(posts(app).length, 0);

  startCashout(app, "20");
  await nextTurn();
  app.scanners[1].decode(cashoutQr);
  app.respond(() => cashoutResult);
  app.finishProgress();
  await nextTurn();
  assert.equal(posts(app).length, 1);
  assert.equal(JSON.parse(posts(app)[0].options.body).points, 20);
  assert.equal(app.element("balance-title").textContent, "Demo cash-out complete");
  assert.match(app.element("cashout-paid").textContent, /₱\s*20/);
  assert.equal(app.element("balance-points").textContent, "3");
  assert.match(content(app.element("balance-history")), /Cashed out.*−20 points.*₱\s*20/);
  app.element("btn-cashout-done").emit("click");
  assert.equal(app.element("btn-cashout").disabled, true);
  assert.equal(app.element("balance-minimum").hidden, false);
});

test("an uncertain cash-out can be retried after reload using the same request ID and another scan", async () => {
  const app = loadApp("web", undefined, { camera: true });
  await showBalance(app);
  startCashout(app, "20");
  await nextTurn();
  app.scanners[0].decode(cashoutQr);
  app.respond(() => { throw new Error("Connection lost after submit"); });
  app.finishProgress();
  await nextTurn();
  assert.match(app.element("balance-message").textContent, /Could not confirm/);
  const originalRequest = JSON.parse(posts(app)[0].options.body);

  const resumed = loadApp("web", undefined, { camera: true, saved: app.saved });
  await showBalance(resumed);
  resumed.element("btn-cashout").emit("click");
  assert.equal(posts(resumed).length, 0);
  await nextTurn();
  resumed.scanners[0].decode(cashoutQr);
  resumed.respond(() => cashoutResult);
  resumed.finishProgress();
  const cancel = resumed.element("modal-driver-balance").emit("cancel");
  assert.equal(cancel.defaultPrevented, true);
  await nextTurn();
  assert.deepEqual(JSON.parse(posts(resumed)[0].options.body), originalRequest);
  assert.equal(resumed.element("balance-title").textContent, "Demo cash-out complete");
});

test("drop-off records show a reward only on credited driver trips", () => {
  const app = loadApp();
  const trip = { trip_id: "old", destination: "Fuente Osmeña Circle" };
  const records = JSON.stringify([trip, { ...trip, trip_id: "new", driver_reward_points: 10 }]);
  app.run(`renderHistory(${records}, true)`);
  const [oldTrip, newTrip] = app.element("history-cards-container").children;
  assert.doesNotMatch(content(oldTrip), /Points earned/);
  assert.match(content(newTrip), /Points earned \+10 points/);
  app.run(`renderHistory(${records}, false)`);
  assert.doesNotMatch(content(app.element("history-cards-container")), /Points earned/);
});

test("an open balance refreshes after a new reward without interrupting amount entry", async () => {
  const app = loadApp();
  const update = (points, dropoffs) => app.run(`useTelemetry(${JSON.stringify({
    ...vehicle, driver: { reward_points: points, recorded_dropoffs: dropoffs }
  })})`);
  const reads = () => app.calls.filter((call) => call.url?.endsWith("/api/driver/balance")).length;
  update(23, 1);
  await showBalance(app);
  assert.equal(reads(), 1);
  app.respond({ ...rewards, points: 33, peso_equivalent: 33 });
  update(33, 2);
  update(33, 2);
  await nextTurn();
  assert.equal(reads(), 2);
  assert.equal(app.element("balance-points").textContent, "33");

  app.element("btn-cashout").emit("click");
  app.respond({ ...rewards, points: 43, peso_equivalent: 43 });
  update(43, 3);
  assert.equal(reads(), 2);
  assert.equal(app.element("cashout-amount-form").hidden, false);
  app.element("btn-cancel-cashout").emit("click");
  await nextTurn();
  assert.equal(reads(), 3);
  assert.equal(app.element("balance-points").textContent, "43");
});

test("cash-out offers camera access guidance without a manual code fallback", async () => {
  const app = loadApp();
  await showBalance(app);
  startCashout(app, "20");
  assert.equal(app.element("cashout-camera").hidden, true);
  assert.match(app.element("balance-message").textContent, /Gabay mobile app.*HTTPS/);
  assert.equal(posts(app).length, 0);
});

test("BLE accepts private paged receipts between range broadcasts", async () => {
  const context = vm.createContext({atob, clearTimeout, setTimeout});
  vm.runInContext(source.split("const stops =")[0], context);
  const outgoing = [];
  context.send = async ({message}) => outgoing.push(JSON.parse(message));
  const ble = vm.runInContext('new GabayRadio({send}, () => {}, () => {}, () => {})',context);
  ble.update("connected");
  const request = ble.request("/api/history");
  const first = Buffer.from('[{"name":"').toString("base64");
  const last = Buffer.from('JY Square"}]').toString("base64");
  ble.receive(JSON.stringify({id:1,part:0,chunk:first,more:true}));
  ble.receive(JSON.stringify({type:"range"}));
  assert.deepEqual(outgoing.at(-1),{id:1,next:1});
  ble.receive(JSON.stringify({id:1,part:1,chunk:last,more:false}));
  assert.equal((await request)[0].name,"JY Square");
  const interrupted = ble.request("/api/state");
  ble.update("disconnected");
  await assert.rejects(interrupted, /interrupted/);
});
