"use strict";

const stops = {
  BEACON01: { name: "Fuente Osmeña Circle", key: "b1" },
  BEACON02: { name: "JY Square / Lahug", key: "b2" }
};
const zones = {
  APPROACHING: "Approaching",
  ARRIVED: "In arrival range",
  TOO_CLOSE: "Below arrival range",
  CRUISING: "Outside approach range"
};
const rangeAlertMaxAgeMs = 1500;
const arrivalRepeatMs = 1000;
const cashoutMinimum = 20;
const cashoutQr = "LK-GABAY-DEMO-CASH-OUT-V1";
const pesoFormat = new Intl.NumberFormat("en-PH", { style: "currency", currency: "PHP", maximumFractionDigits: 0 });
const pointsFormat = new Intl.NumberFormat("en-PH");
const rewardDateFormat = new Intl.DateTimeFormat("en-PH", { dateStyle: "medium", timeStyle: "short" });
const cameraModes = {
  exit: {
    reader: "qr-reader", button: "btn-start-camera", status: "scanner-status",
    isOpen: () => $("modal-dropoff").open,
    instruction: "Point the camera at the exit QR code.",
    onScan: (code) => void submitExit(code),
    onError() {
      $("exit-code-form").closest("details").open = true;
      message(this.status, "Could not open the camera. Check camera permission or enter the printed code.");
    }
  },
  cashout: {
    reader: "cashout-qr-reader", button: "btn-reopen-cashout-camera", status: "cashout-camera-status",
    isOpen: () => $("modal-driver-balance").open && cashoutStage === "scan",
    instruction: "Point the camera at the Gabay Cash-Out QR.",
    onScan: scanCashoutQr,
    onError() {
      message(this.status, "Could not open the camera. Allow camera access and try again.");
    }
  }
};
const $ = (id) => document.getElementById(id);
const all = (selector) => [...document.querySelectorAll(selector)];
const stored = (key, fallback) => {
  try { return JSON.parse(localStorage.getItem(key)) ?? fallback; }
  catch { return fallback; }
};

const nativeApp = window.Capacitor?.isNativePlatform?.() ?? false;
const defaultOrigin = nativeApp || location.protocol === "file:"
  ? "http://192.168.137.1:8000"
  : location.origin;
// Retain the previous storage key for rides and pending cash-outs across upgrades.
const origin = parseOrigin(localStorage.getItem("lk_server_host") || "") || defaultOrigin;
let role = localStorage.getItem("lk_role");
let rides = stored("lk_rides", {});
if (!rides || Array.isArray(rides) || typeof rides !== "object") rides = {};
const oldSessionId = localStorage.getItem("lk_session_id");
if (oldSessionId && !rides[origin]) {
  rides[origin] = {
    sessionId: oldSessionId,
    beacon: localStorage.getItem("lk_pinned_beacon"),
    verify: true
  };
  localStorage.setItem("lk_rides", JSON.stringify(rides));
}
for (const key of ["lk_session_id", "lk_pinned_beacon", "lk_pinned_dest"]) {
  localStorage.removeItem(key);
}

let ride = loadRide();
let rideConfirmed = false;
let rideRevision = 0;
let operationPending = false;
let unconfirmedPin = null;
let pendingExitCode = null;
let modal = null;
let camera = null;
let connection = "connecting";
let generation = 0;
let telemetry = null;
let telemetryAt = 0;
let arrivalTimer = null;
let lastArrivalPulse = null;
let lastSocketAttempt = 0;
let socket = null;
let stateRequest = false;
let rideRequest = false;
let historyRequest = 0;
let nextRideCheck = 0;
const radio = nativeApp ? new GabayRadio(window.Capacitor.Plugins?.GabayBLE, radioChanged,
  packet => {
    if (radio.status === "connected") useTelemetry(vehicleReading(packet));
  },
  session => {
    if (session === ride.sessionId) void reconcileRide();
  }) : null;

function radioHint() {
  return {
    bluetooth_off: "Turn on Bluetooth to connect to Gabay.",
    denied: "Allow Gabay to use Bluetooth or Nearby Devices in your phone settings.",
    unsupported: "Bluetooth is unavailable on this phone.",
    connected: "Bluetooth connected. Waiting for the onboard laptop and USB link.",
    connecting: "Connecting to Gabay on board…"
  }[radio.status] || "Looking for Gabay nearby. Keep Bluetooth on and stay near the vehicle.";
}

function radioChanged(status) {
  if (status === "connected") {
    if (connection !== "online") void checkConnection();
    syncRideMonitor();
    return;
  }
  generation++;
  stateRequest = rideRequest = false;
  telemetry = null;
  telemetryAt = 0;
  setConnection(["scanning", "connecting"].includes(status) ? "connecting" : "offline");
  render();
}

function syncRideMonitor() {
  if (!radio || !radio.started) return;
  if (role === "passenger" && ride.verify) {
    // A brief loss of signal must not discard a native Lock Screen ride.
    if (rideConfirmed && stops[ride.beacon]) {
      radio.track(ride.beacon, stops[ride.beacon].name, ride.sessionId);
    }
  } else {
    radio.track("", "", "");
  }
}
let balanceRequest = 0;
let balanceSignal = null;
let driverBalance = null;
let cashoutStage = "balance";
let cashoutPoints = 0;
let cashoutRetry = null;
let cashoutTimer = null;

function parseOrigin(input) {
  const value = input.trim();
  if (!value || /[\s\\%]/.test(value) || value.startsWith("/")) return null;
  try {
    const explicitScheme = /^https?:\/\//i.test(value);
    const url = new URL(explicitScheme ? value : "http://" + value);
    if (!["http:", "https:"].includes(url.protocol) || url.username || url.password ||
        url.pathname !== "/" || url.search || url.hash) return null;
    if (!explicitScheme && !url.port && !/:\d+$/.test(value)) url.port = "8000";
    return url.origin;
  } catch {
    return null;
  }
}

function randomId() {
  const bytes = crypto.getRandomValues(new Uint8Array(16));
  return Array.from(bytes, (byte) => byte.toString(16).padStart(2, "0")).join("");
}

function newRide() {
  return { sessionId: "sess_" + randomId(), beacon: null, verify: false };
}

function loadRide() {
  const saved = rides[origin];
  if (typeof saved?.sessionId !== "string" || !saved.sessionId) return newRide();
  return {
    sessionId: saved.sessionId,
    beacon: Object.hasOwn(stops, saved.beacon) ? saved.beacon : null,
    verify: Boolean(saved.verify || saved.beacon)
  };
}

function saveRide() {
  rides[origin] = ride;
  localStorage.setItem("lk_rides", JSON.stringify(rides));
}

function setText(id, text) {
  const element = $(id);
  if (element.textContent !== String(text)) element.textContent = text;
}

function message(id, text = "", tone = "error") {
  const element = $(id);
  setText(id, text);
  element.dataset.tone = tone;
  element.hidden = !text;
}

async function request(path, body) {
  if (radio) {
    const data = await radio.request(path, body);
    return path === "/api/state" ? vehicleReading(data) : data;
  }
  const url = location.origin + path;
  const options = { cache: "no-store" };
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), 5000);
  options.signal = controller.signal;
  if (body) {
    options.method = "POST";
    options.headers = { "Content-Type": "application/json" };
    options.body = JSON.stringify(body);
  }
  try {
    const response = await fetch(url, options);
    if (!response.ok) throw new Error("Server returned HTTP " + response.status);
    return await response.json();
  } finally {
    clearTimeout(timeout);
  }
}

function setConnection(next) {
  if (connection !== "online" && next === "online" && ride.verify) rideConfirmed = false;
  connection = next;
  if (radio) {
    const status = next === "online" ? (telemetry?.state.telemetry_source === "simulated" ?
      "Simulation" : "Bluetooth online") : next === "connecting" ? "Searching…" : "Offline";
    $("connection-status").dataset.state = next;
    setText("connection-text", status);
    $("connection-help").hidden = next === "online";
    setText("connection-help", radioHint());
    return;
  }
  const simulated = next === "online" && telemetry?.state.telemetry_source === "simulated";
  $("connection-status").dataset.state = next;
  setText("connection-text", simulated ? "Simulation" :
    { online: "Dashboard online", offline: "Dashboard offline", connecting: "Connecting…" }[next]);
  $("connection-help").hidden = next !== "offline";
}

function isVehicleState(data) {
  return Number.isFinite(data?.state?.tally_b1) && Number.isFinite(data.state.tally_b2);
}

function useTelemetry(data) {
  if (!isVehicleState(data)) return false;
  const verifyOnConnect = radio && connection !== "online" && ride.verify;
  telemetry = data;
  telemetryAt = Date.now();
  setConnection("online");
  render();
  refreshChangedBalance();
  if (verifyOnConnect) void reconcileRide();
  return true;
}

function openSocket() {
  if (nativeApp || socket) return;
  lastSocketAttempt = Date.now();
  const address = new URL("/ws", location.origin);
  address.protocol = address.protocol === "https:" ? "wss:" : "ws:";
  try {
    const candidate = new WebSocket(address);
    socket = candidate;
    candidate.addEventListener("message", (event) => {
      if (socket !== candidate) return;
      try {
        const data = JSON.parse(event.data);
        if (data.type === "telemetry") useTelemetry(data);
      } catch (error) {
        console.warn("Ignoring invalid telemetry", error);
      }
    });
    candidate.addEventListener("close", () => {
      if (socket === candidate) socket = null;
    });
    candidate.addEventListener("error", () => candidate.close());
  } catch (error) {
    console.warn("Live updates unavailable", error);
  }
}

function closeSocket() {
  const previous = socket;
  socket = null;
  previous?.close();
}

async function checkConnection() {
  const now = Date.now();
  const version = generation;
  if (radio && radio.status !== "connected") return;
  if (!radio && now - lastSocketAttempt >= 5000) {
    if (socket && now - telemetryAt >= 7000) closeSocket();
    openSocket();
  }
  if (telemetryAt && now - telemetryAt >= 6000) {
    telemetry = null;
    setConnection("offline");
    render();
  }
  if (!stateRequest && now - telemetryAt >= 2500) {
    stateRequest = true;
    const previousTelemetry = telemetry;
    try {
      const data = await request("/api/state");
      if (version !== generation) return;
      if (!isVehicleState(data)) throw new Error("Invalid vehicle state");
      if (telemetry === previousTelemetry || !telemetry) useTelemetry(data);
    } catch {
      if (version !== generation) return;
      if (Date.now() - telemetryAt >= 6000) {
        telemetry = null;
        setConnection("offline");
        render();
      }
    } finally {
      if (version === generation) stateRequest = false;
    }
  }
  if (version === generation && (!radio || !rideConfirmed || now >= nextRideCheck)) {
    nextRideCheck = now + 10000;
    void reconcileRide();
  }
}

function restartConnection() {
  generation += 1;
  stateRequest = false;
  rideRequest = false;
  closeSocket();
  telemetry = null;
  telemetryAt = 0;
  lastSocketAttempt = 0;
  setConnection("connecting");
  render();
  void checkConnection();
}

function selectRole(nextRole) {
  role = ["passenger", "driver"].includes(nextRole) ? nextRole : "role-select";
  localStorage.setItem("lk_role", role);
  for (const view of ["role-select", "passenger", "driver"]) {
    $("view-" + view).hidden = view !== role;
  }
  $("btn-switch-role").hidden = role === "role-select";
  message("app-message");
  render();
  void reconcileRide();
}

function stopReading(state, beacon) {
  const key = stops[beacon]?.key;
  const distance = state?.[key + "_dist_m"];
  return Number.isFinite(distance) && distance > 0
    ? { distance: distance.toFixed(2) + " m", zone: state[key + "_proximity"] }
    : null;
}

function render() {
  syncRideMonitor();
  const state = connection === "online" ? telemetry?.state : null;
  if (role !== "passenger") stopArrivalAlert();
  if (role === "passenger") renderPassenger(state);
  if (role === "driver") {
    const driver = state ? telemetry.driver : null;
    setText("drv-name", driver?.name || "Route 17B · Colon–Lahug");
    setText("drv-total", state ? state.tally_b1 + state.tally_b2 : "—");
    setText("drv-completed", driver?.recorded_dropoffs ?? "—");
    for (const [beacon, stop] of Object.entries(stops)) {
      const reading = stopReading(state, beacon);
      const tally = state?.["tally_" + stop.key];
      setText("drv-tally-" + stop.key, tally ?? "—");
      setText("drv-riders-" + stop.key, tally === 1 ? "rider" : "riders");
      setText("drv-dist-" + stop.key, reading ? reading.distance + " · " +
        (zones[reading.zone] || "Distance available") : state ? "No beacon reading" : "No live connection");
    }
    $("btn-driver-history").disabled = !state;
  }
}

function renderPassenger(state) {
  const stop = stops[ride.beacon];
  const online = connection === "online";
  const checkingRide = ride.verify && !rideConfirmed;
  const reading = !checkingRide && stop ? stopReading(state, ride.beacon) : null;
  const canEdit = online && !checkingRide && !operationPending;
  const zone = reading?.zone;
  const zoneGuidance = {
    APPROACHING: "Your stop is approaching. Allow arrival notifications and wait for the jeepney to stop.",
    ARRIVED: "Gabay vibrates every second while open. Check the arrival notification when locked. Wait for the jeepney to stop before using the exit placard.",
    TOO_CLOSE: "The beacon is below the arrival range. Check your stop with the driver.",
    CRUISING: "Your stop is registered. Allow notifications for an alert when the onboard device comes within 10 cm of your stop beacon."
  };

  setText("pinned-dest-title", stop?.name || "Where are you getting off?");
  setText("pinned-dist-val", reading?.distance || "—");
  const status = !online ? (connection === "connecting" ? "Connecting…" : "Offline") :
    checkingRide ? "Checking your ride…" : !stop ? "Choose a stop" :
    zones[zone] || "Waiting for beacon";
  $("pinned-status-badge").dataset.state = zone || "";
  setText("pinned-status-badge", status);

  let guidance = "Choose a stop after boarding to let the driver know where you plan to get off.";
  if (!online && radio) guidance = radioHint();
  else if (!online) guidance = connection === "connecting" ? "Connecting to the onboard server." :
    "Check the dashboard server and USB connection.";
  else if (checkingRide) guidance = "Checking your registered ride with the onboard server.";
  else if (stop) guidance = zoneGuidance[zone] || "Your stop is registered. Waiting for a nearby stop beacon reading.";
  setText("passenger-guidance", guidance);

  $("btn-choose-stop").textContent = stop ? "Change stop" : "Choose a stop";
  $("btn-choose-stop").disabled = !canEdit;
  $("btn-scan-exit").hidden = !stop;
  $("btn-scan-exit").disabled = !canEdit;
  for (const node of all("[data-stop]")) {
    const selected = node.dataset.stop === ride.beacon;
    node.classList.toggle("selected", selected);
    if (selected) node.setAttribute("aria-current", "true");
    else node.removeAttribute("aria-current");
  }
  for (const button of all("[data-pin]")) {
    const selected = button.dataset.pin === ride.beacon;
    button.disabled = !canEdit || selected;
    if (selected) button.setAttribute("aria-current", "true");
    else button.removeAttribute("aria-current");
  }
  syncRideMonitor();
  updateArrivalAlert();
}

function atSelectedStop() {
  const stop = stops[ride.beacon];
  const state = telemetry?.state;
  if (role !== "passenger" || !rideConfirmed || operationPending || document.hidden ||
      connection !== "online" || !stop || state?.telemetry_source !== "device" ||
      Date.now() - telemetryAt > rangeAlertMaxAgeMs) return false;

  // The device can briefly keep ARRIVED latched after leaving the stop.
  const distance = state[stop.key + "_dist_m"];
  return state[stop.key + "_proximity"] === "ARRIVED" &&
    Number.isFinite(distance) && distance >= 0.01 && distance <= 0.10;
}

function stopArrivalAlert() {
  if (arrivalTimer === null) return;
  clearTimeout(arrivalTimer);
  arrivalTimer = null;
}

function updateArrivalAlert() {
  if (!atSelectedStop()) {
    stopArrivalAlert();
    return;
  }
  // Live updates arrive much faster than the vibration cadence.
  if (arrivalTimer !== null) return;
  const now = Date.now();
  const sameStop = lastArrivalPulse?.sessionId === ride.sessionId && lastArrivalPulse.beacon === ride.beacon;
  const elapsed = sameStop ? now - lastArrivalPulse.at : arrivalRepeatMs;
  // Brief signal dropouts must not cause extra pulses on re-entry.
  if (elapsed >= arrivalRepeatMs || elapsed < 0) {
    lastArrivalPulse = { sessionId: ride.sessionId, beacon: ride.beacon, at: now };
    playArrivalAlert();
  }
  arrivalTimer = setTimeout(() => {
    arrivalTimer = null;
    updateArrivalAlert();
  }, arrivalRepeatMs - (now - lastArrivalPulse.at));
}

function playArrivalAlert() {
  const haptics = window.Capacitor?.Plugins?.Haptics;
  if (nativeApp && haptics?.vibrate) {
    const pulse = haptics.vibrate({ duration: 500 });
    void pulse?.catch((error) => console.warn("Could not play the stop alert", error));
  } else {
    navigator.vibrate?.(500);
  }
}

function showDialog(id) {
  const next = $(id);
  if (modal === next && next.open) return;
  modal?.close();
  modal = next;
  modal.showModal();
}

function setPending(pending) {
  operationPending = pending;
  $("btn-switch-role").disabled = pending;
  $("btn-server-settings").disabled = pending;
  $("btn-confirm-early").disabled = pending;
  $("exit-code-form").querySelector("button").disabled = pending;
  $("btn-start-camera").disabled = pending || Boolean(camera);
  render();
}

async function reconcileRide() {
  if (role !== "passenger" || connection !== "online" || operationPending || rideRequest || !ride.verify) return;
  const version = generation;
  const sessionId = ride.sessionId;
  const revision = rideRevision;
  rideRequest = true;
  try {
    const response = await request("/api/passenger/ride?session_id=" + encodeURIComponent(sessionId));
    if (version !== generation || role !== "passenger" || sessionId !== ride.sessionId ||
        revision !== rideRevision || operationPending) return;
    if (response.status === "ALREADY_COMPLETED" && response.trip) {
      completeRide(response.trip);
    } else if (response.status === "PINNED" && Object.hasOwn(stops, response.beacon_id)) {
      rideConfirmed = true;
      if (ride.beacon !== response.beacon_id) {
        ride.beacon = response.beacon_id;
        saveRide();
      }
      finishPinRecovery();
    } else if (response.status === "NO_ACTIVE_TRIP") {
      confirmNoActiveRide();
      finishPinRecovery();
    }
  } catch {
    if (version === generation && role === "passenger" && sessionId === ride.sessionId &&
        revision === rideRevision && !rideConfirmed) {
      setText("passenger-guidance", "The server could not verify your ride. Reconnecting…");
    }
  } finally {
    if (version === generation) rideRequest = false;
  }
  if (version === generation && role === "passenger" && rideConfirmed) renderPassenger(telemetry?.state);
}

function finishPinRecovery() {
  const attemptedStop = unconfirmedPin;
  unconfirmedPin = null;
  if (!attemptedStop || modal?.id !== "modal-pin" || !modal.open) return;
  if (ride.beacon === attemptedStop) {
    message("pin-message");
    modal.close();
  } else {
    message("pin-message", ride.beacon ?
      `Your selected stop is still ${stops[ride.beacon].name}. Choose a stop to try again.` :
      "No stop was registered. Choose a stop to try again.");
  }
}

function confirmNoActiveRide() {
  const hadStop = Boolean(ride.beacon);
  // A second response may still arrive for a request that timed out. Keep this ID.
  ride.beacon = null;
  ride.verify = false;
  rideConfirmed = true;
  saveRide();
  if (hadStop) {
    if (["modal-dropoff", "modal-early-alight"].includes(modal?.id)) modal.close();
    message("app-message", "The server has no active ride for this device. Choose a stop to register again.");
  }
}

async function pinStop(beacon) {
  if (!modal?.open || modal.id !== "modal-pin" || connection !== "online" || operationPending) return;
  const sessionId = ride.sessionId;
  rideRevision += 1;
  unconfirmedPin = null;
  ride.verify = true;
  saveRide();
  setPending(true);
  message("pin-message");
  try {
    const response = await request("/api/pin", { session_id: sessionId, beacon_id: beacon });
    if (response.status === "ALREADY_COMPLETED" && response.trip) {
      completeRide(response.trip);
      return;
    }
    if (response.status !== "PINNED") {
      message("pin-message", response.message || response.error || "The server could not save your stop.");
      return;
    }
    ride.beacon = beacon;
    rideConfirmed = true;
    saveRide();
    message("app-message");
    modal.close();
  } catch {
    unconfirmedPin = beacon;
    rideConfirmed = false;
    message("pin-message", "The app is checking whether the server saved your stop.");
  } finally {
    setPending(false);
  }
}

function cameraAvailable() {
  return typeof window.Html5Qrcode === "function" && Boolean(navigator.mediaDevices?.getUserMedia);
}

function openExit() {
  if (!ride.beacon || !rideConfirmed || connection !== "online" || operationPending) return;
  pendingExitCode = null;
  $("exit-code").value = "";
  message("dropoff-message");
  const available = cameraAvailable();
  $("btn-start-camera").hidden = !available;
  $("btn-start-camera").disabled = false;
  $("exit-code-form").closest("details").open = !available;
  message("scanner-status", available ? "" :
    "Camera scanning is unavailable here. Enter the code printed on the exit placard.");
  showDialog("modal-dropoff");
}

async function startCamera(purpose = "exit") {
  const mode = cameraModes[purpose];
  if (!mode.isOpen() || operationPending || !cameraAvailable()) return;
  if (camera) {
    if (camera.cancelled || camera.purpose !== purpose) {
      message(mode.status, "The camera is closing. Try opening it again.");
    }
    return;
  }
  let task;
  $(mode.button).disabled = true;
  if (purpose === "exit") message("dropoff-message");
  message(mode.status, "Opening the camera…", "success");
  try {
    const qrFormat = window.Html5QrcodeSupportedFormats?.QR_CODE;
    const config = purpose === "cashout" && qrFormat != null ? { formatsToSupport: [qrFormat] } : undefined;
    task = { purpose, scanner: new window.Html5Qrcode(mode.reader, config), started: false, cancelled: false };
    camera = task;
    await task.scanner.start({ facingMode: "environment" }, { fps: 8 }, (code) => {
      if (!task.cancelled && mode.isOpen()) mode.onScan(code);
    });
    task.started = true;
    if (task.cancelled || !mode.isOpen()) {
      await releaseCamera(task);
    } else {
      if (purpose === "cashout") $(mode.button).hidden = true;
      message(mode.status, mode.instruction, "success");
    }
  } catch {
    if (task) await releaseCamera(task);
    else $(mode.button).disabled = operationPending;
    if (!task?.cancelled && mode.isOpen()) mode.onError();
  }
}

function stopCamera(purpose) {
  if (!camera || (purpose && camera.purpose !== purpose)) return;
  camera.cancelled = true;
  if (camera.started) void releaseCamera(camera);
}

async function releaseCamera(task) {
  if (task.releasing) return;
  task.releasing = true;
  try {
    if (task.started) await task.scanner.stop();
    task.scanner.clear();
  } catch (error) {
    console.warn("Could not clear the scanner", error);
  } finally {
    if (camera === task) {
      const mode = cameraModes[task.purpose];
      camera = null;
      $(mode.reader).replaceChildren();
      $(mode.button).disabled = operationPending;
      if (task.purpose === "cashout") $(mode.button).hidden = false;
      if (task.cancelled) message(mode.status);
    }
  }
}

async function submitExit(input, forceEarly = false) {
  const code = input?.trim();
  const feedback = forceEarly ? "early-message" : "dropoff-message";
  const dialogId = forceEarly ? "modal-early-alight" : "modal-dropoff";
  if (!code || operationPending || !$(dialogId).open) return;
  if (!ride.beacon || connection !== "online") {
    message(feedback, "Reconnect to the onboard server to confirm your drop-off.");
    return;
  }
  stopCamera("exit");
  rideRevision += 1;
  setPending(true);
  message(feedback);
  try {
    const response = await request("/api/passenger/dropoff", {
      session_id: ride.sessionId, qr_code: code, force_early: forceEarly
    });
    if (response.status === "EARLY_ALIGHTING_CONFIRMATION") {
      pendingExitCode = code;
      const selectedStop = stops[ride.beacon].name;
      const currentStop = stops[response.current_location]?.name;
      const location = currentStop ? `The beacon indicates ${currentStop}. Your selected stop is ${selectedStop}.` :
        `The beacon could not verify arrival at ${selectedStop}.`;
      setText("early-alight-msg", location + " Confirm only after the jeepney has stopped and you are getting off here.");
      message("early-message");
      showDialog("modal-early-alight");
    } else if (["DROP_OFF_SUCCESS", "ALREADY_COMPLETED"].includes(response.status) && response.trip) {
      completeRide(response.trip);
    } else if (response.status === "NO_ACTIVE_TRIP") {
      confirmNoActiveRide();
    } else {
      message(feedback, response.message || "This code could not be verified. Check the exit placard and try again.");
    }
  } catch {
    message(feedback, "Could not confirm drop-off. Check your connection and try again.");
  } finally {
    setPending(false);
  }
}

function localHistory() {
  const history = stored("lk_local_history", []);
  return Array.isArray(history) ? history.filter((trip) => trip?.trip_id) : [];
}

function completeRide(trip) {
  const previous = localHistory().filter((record) => record.trip_id !== trip.trip_id ||
    record.session_id !== trip.session_id);
  localStorage.setItem("lk_local_history", JSON.stringify([trip, ...previous]));
  ride = newRide();
  rideConfirmed = true;
  saveRide();
  unconfirmedPin = null;
  pendingExitCode = null;
  message("app-message");
  writeReceipt($("complete-summary-box"), trip);
  render();
  showDialog("modal-trip-complete");
}

function writeReceipt(container, trip, driverView = false) {
  const rows = [
    ["Trip ID", trip.trip_id], ["Selected destination", trip.destination],
    ["Stop at exit", trip.early_exit ? stops[trip.exit_beacon_id]?.name || "Stop not verified" : null],
    ["Dropped off", trip.dropoff_time], ["Vehicle", trip.vehicle_plate],
    ["Beacon distance at drop-off", Number.isFinite(trip.uwb_distance_m) ? trip.uwb_distance_m.toFixed(2) + " m" : null]
  ];
  if (driverView) {
    rows.push(["Recorded by", trip.verification_type === "PHYSICAL_BUTTON_CONFIRMED" ?
      "Onboard device" : "Passenger app"]);
    if (Number.isSafeInteger(trip.driver_reward_points) && trip.driver_reward_points > 0) {
      rows.push(["Points earned", "+" + pointsLabel(trip.driver_reward_points)]);
    }
  }
  container.replaceChildren();
  for (const [label, value] of rows) {
    if (value == null || value === "") continue;
    const row = document.createElement("div");
    row.className = "receipt-line";
    const name = document.createElement("span");
    name.textContent = label;
    const detail = document.createElement("strong");
    detail.textContent = value;
    row.append(name, detail);
    container.append(row);
  }
}

function renderHistory(trips, driverView) {
  const container = $("history-cards-container");
  container.replaceChildren();
  if (!trips.length) {
    container.textContent = driverView ? "No drop-offs recorded yet." : "Your completed rides will appear here.";
    return;
  }
  for (const trip of trips) {
    const item = document.createElement("details");
    item.className = "history-item";
    const summary = document.createElement("summary");
    const title = document.createElement("strong");
    title.textContent = trip.destination || "Recorded drop-off";
    const date = document.createElement("span");
    date.textContent = trip.timestamp || trip.dropoff_time || "";
    summary.append(title, date);
    const receipt = document.createElement("div");
    receipt.className = "receipt";
    writeReceipt(receipt, trip, driverView);
    item.append(summary, receipt);
    container.append(item);
  }
}

async function openHistory() {
  const driverView = role === "driver";
  setText("history-title", driverView ? "Drop-off records" : "Trip history");
  showDialog("modal-history");
  if (!driverView) {
    renderHistory(localHistory(), false);
    return;
  }
  const id = ++historyRequest;
  setText("history-cards-container", "Loading drop-off records…");
  try {
    const trips = await request("/api/history");
    if (!Array.isArray(trips)) throw new Error("Invalid drop-off records");
    if (id === historyRequest) renderHistory(trips.filter((trip) => trip?.trip_id), true);
  } catch {
    if (id === historyRequest) {
      setText("history-cards-container", "Could not load drop-off records. Reconnect to the server and open the records again.");
    }
  }
}

function pointsLabel(points) {
  return pointsFormat.format(points) + (points === 1 ? " point" : " points");
}

function validBalance(balance) {
  return Number.isSafeInteger(balance?.points) && balance.points >= 0 &&
    Number.isSafeInteger(balance.peso_equivalent) && balance.peso_equivalent >= 0 &&
    Array.isArray(balance.history);
}

function validRewardEvent(event) {
  return event && ["earned", "cash_out"].includes(event.type) &&
    Number.isSafeInteger(event.points) && event.points > 0 &&
    typeof event.timestamp === "string" && Number.isFinite(Date.parse(event.timestamp)) &&
    (event.type === "earned" || (Number.isSafeInteger(event.peso_amount) && event.peso_amount >= 0));
}

function renderBalance(balance, status = "") {
  driverBalance = balance;
  setText("balance-points", balance ? pointsFormat.format(balance.points) : "—");
  setText("balance-pesos", balance ? pesoFormat.format(balance.peso_equivalent) : "—");
  setText("cashout-label", cashoutRetry ? "Retry Cash Out" : "Cash Out");
  $("btn-cashout").disabled = !cashoutRetry && (!balance || balance.points < cashoutMinimum);
  $("balance-minimum").hidden = !balance || balance.points >= cashoutMinimum || Boolean(cashoutRetry);
  const history = $("balance-history");
  history.replaceChildren();
  const events = balance?.history.filter(validRewardEvent) ?? [];
  setText("balance-history-status", status || (events.length ? "" : "No points activity yet."));
  for (const event of events) {
    const paid = event.type === "cash_out";
    const row = document.createElement("li");
    row.className = "balance-entry";
    row.dataset.type = event.type;
    const details = document.createElement("div");
    const label = document.createElement("strong");
    label.textContent = paid ? "Cashed out" : "Earned";
    const date = document.createElement("time");
    date.dateTime = event.timestamp;
    date.textContent = rewardDateFormat.format(new Date(event.timestamp));
    details.append(label, date);
    const amount = document.createElement("div");
    const points = document.createElement("strong");
    points.textContent = (paid ? "−" : "+") + pointsLabel(event.points);
    amount.append(points);
    if (paid) {
      const pesos = document.createElement("small");
      pesos.textContent = pesoFormat.format(event.peso_amount);
      amount.append(pesos);
    }
    row.append(details, amount);
    history.append(row);
  }
}

function pendingCashoutKey(serverOrigin = origin) {
  return "lk_pending_cashout:" + serverOrigin;
}

function pendingCashout() {
  const pending = stored(pendingCashoutKey(), null);
  return typeof pending?.request_id === "string" && /^cash_[a-f0-9]{32}$/.test(pending.request_id) &&
    Number.isSafeInteger(pending.points) && pending.points >= cashoutMinimum ? pending : null;
}

function setCashoutStage(stage) {
  cashoutStage = stage;
  const progress = stage === "loading" || stage === "submitting";
  $("balance-overview").hidden = stage !== "balance";
  $("cashout-amount-form").hidden = stage !== "amount";
  $("cashout-camera").hidden = stage !== "scan";
  $("cashout-progress").hidden = !progress;
  $("cashout-result").hidden = stage !== "result";
  $("cashout-actions").hidden = !["amount", "scan", "loading"].includes(stage);
  $("btn-close-balance").disabled = stage === "submitting";
  setText("balance-title", stage === "balance" ? "Balance" :
    stage === "result" ? "Demo cash-out complete" : "Cash out");
  if (progress) setText("cashout-progress-label", stage === "loading" ?
    "Preparing demo cash-out…" : "Confirming with the server…");
  if (stage === "amount") $("cashout-points").focus();
  else $("balance-title").focus();
}

function rewardTelemetry() {
  const driver = telemetry?.driver;
  if (!Number.isSafeInteger(driver?.reward_points) || !Number.isSafeInteger(driver.recorded_dropoffs)) return null;
  return driver.reward_points + ":" + driver.recorded_dropoffs;
}

function refreshChangedBalance() {
  if (role !== "driver" || cashoutStage !== "balance" || !$("modal-driver-balance").open) return;
  const signal = rewardTelemetry();
  if (signal !== null && signal !== balanceSignal) void refreshBalance(true);
}

async function refreshBalance(keepCurrent = false) {
  const serverOrigin = origin;
  const version = ++balanceRequest;
  const isCurrent = () => version === balanceRequest && role === "driver" &&
    origin === serverOrigin && $("modal-driver-balance").open;
  balanceSignal = rewardTelemetry();
  if (!keepCurrent) renderBalance(null, "Loading balance…");
  try {
    const balance = await request("/api/driver/balance", undefined, serverOrigin);
    if (!validBalance(balance)) throw new Error("Invalid driver balance");
    if (isCurrent()) renderBalance(balance);
  } catch {
    if (isCurrent()) renderBalance(keepCurrent ? driverBalance : null,
      "Could not load the latest balance. Check the server connection and reopen Balance.");
  }
}

function openBalance() {
  if (role !== "driver" || $("modal-driver-balance").open) return;
  cashoutRetry = pendingCashout();
  showDialog("modal-driver-balance");
  setCashoutStage("balance");
  message("balance-message", cashoutRetry ?
    "A previous cash-out needs confirmation. Scan the cash-out QR again to retry the same request." : "");
  void refreshBalance();
}

function beginCashout() {
  if (cashoutStage !== "balance" || !$("modal-driver-balance").open) return;
  cashoutRetry = pendingCashout();
  if (cashoutRetry) {
    openCashoutCamera(cashoutRetry.points);
    return;
  }
  if (!driverBalance || driverBalance.points < cashoutMinimum) return;
  $("cashout-points").value = "";
  setText("cashout-amount-guide", "Enter a whole number from " + pointsFormat.format(cashoutMinimum) +
    " to " + pointsFormat.format(driverBalance.points) + " points.");
  message("balance-message");
  setCashoutStage("amount");
}

function submitCashoutAmount(event) {
  event.preventDefault();
  if (cashoutStage !== "amount" || !$("modal-driver-balance").open) return;
  const value = $("cashout-points").value.trim();
  const points = Number(value);
  if (!/^\d+$/.test(value) || !Number.isSafeInteger(points) ||
      points < cashoutMinimum || !driverBalance || points > driverBalance.points) {
    message("balance-message", $("cashout-amount-guide").textContent);
    return;
  }
  openCashoutCamera(points);
}

function openCashoutCamera(points) {
  if (!cameraAvailable()) {
    message("balance-message", nativeApp ?
      "The camera is unavailable. Check camera access in your device settings." :
      "Use the Gabay mobile app or open Gabay over HTTPS to scan the cash-out QR.");
    return;
  }
  cashoutPoints = points;
  message("balance-message");
  message("cashout-camera-status");
  setText("cashout-scan-guide", "Scan the Gabay Cash-Out QR to cash out " + pointsLabel(points) + ".");
  setCashoutStage("scan");
  void startCamera("cashout");
}

function scanCashoutQr(code) {
  if (cashoutStage !== "scan" || !$("modal-driver-balance").open) return;
  if (code !== cashoutQr) {
    message("cashout-camera-status", "Wrong code. Scan the Gabay Cash-Out QR on the driver placard.");
    return;
  }
  stopCamera("cashout");
  setCashoutStage("loading");
  cashoutTimer = setTimeout(() => void finishCashout(code), 1000);
}

function cancelCashout() {
  if (!["amount", "scan", "loading"].includes(cashoutStage)) return;
  clearTimeout(cashoutTimer);
  stopCamera("cashout");
  setCashoutStage("balance");
  message("balance-message", cashoutRetry ?
    "The previous cash-out still needs confirmation. You can retry from Balance." : "");
  refreshChangedBalance();
}

async function finishCashout(qrCode) {
  if (cashoutStage !== "loading" || !$("modal-driver-balance").open || document.hidden) return;
  const serverOrigin = origin;
  const pending = pendingCashout();
  if (pending && pending.request_id !== cashoutRetry?.request_id) {
    cashoutRetry = pending;
    setCashoutStage("balance");
    message("balance-message", "A previous cash-out needs confirmation. Retry it from Balance.");
    void refreshBalance();
    return;
  }
  const attempt = cashoutRetry ?? { request_id: "cash_" + randomId(), points: cashoutPoints };
  const storageKey = pendingCashoutKey(serverOrigin);
  try {
    localStorage.setItem(storageKey, JSON.stringify(attempt));
  } catch {
    setCashoutStage("balance");
    message("balance-message", "Gabay could not save the cash-out request. Check that this app can store data.");
    return;
  }
  cashoutRetry = attempt;
  setCashoutStage("submitting");
  const errors = {
    INVALID_QR: "The server rejected this QR. Scan the Gabay Cash-Out QR again.",
    INVALID_AMOUNT: "Enter a valid cash-out amount and try again.",
    INSUFFICIENT_POINTS: "Your balance changed. Enter an amount within the available points.",
    REQUEST_CONFLICT: "This cash-out request could not be reused. Check your points history before trying again."
  };
  try {
    const result = await request("/api/driver/cashout", { ...attempt, qr_code: qrCode }, serverOrigin);
    const confirmed = result?.status === "CASH_OUT_SUCCESS" &&
      result.transaction?.type === "cash_out" && validRewardEvent(result.transaction) &&
      result.transaction.points === attempt.points;
    if (!validBalance(result?.balance) || (!confirmed && !Object.hasOwn(errors, result.status))) {
      throw new Error("Invalid cash-out result");
    }
    if (pendingCashout()?.request_id === attempt.request_id) localStorage.removeItem(storageKey);
    cashoutRetry = pendingCashout();
    balanceRequest += 1;
    renderBalance(result.balance);
    if (confirmed) {
      setText("cashout-paid", pesoFormat.format(result.transaction.peso_amount));
      setText("cashout-result-points", pointsLabel(result.transaction.points) + " cashed out");
      message("balance-message");
      setCashoutStage("result");
    } else {
      setCashoutStage("balance");
      message("balance-message", errors[result.status]);
      refreshChangedBalance();
    }
  } catch {
    setCashoutStage("balance");
    message("balance-message", "Could not confirm the result. Scan the cash-out QR again to retry the same request.");
    void refreshBalance();
  }
}


for (const button of all("[data-role]")) {
  button.addEventListener("click", () => selectRole(button.dataset.role));
}
for (const button of all("[data-pin]")) {
  button.addEventListener("click", () => void pinStop(button.dataset.pin));
}
for (const dialog of all("dialog")) {
  dialog.addEventListener("cancel", (event) => {
    if (operationPending || (dialog.id === "modal-driver-balance" && cashoutStage === "submitting")) {
      event.preventDefault();
    }
  });
  dialog.addEventListener("close", () => {
    if (dialog.open) return;
    if (modal === dialog) modal = null;
    if (dialog.id === "modal-dropoff") stopCamera("exit");
    if (dialog.id === "modal-early-alight") pendingExitCode = null;
    if (dialog.id === "modal-history") historyRequest += 1;
    if (dialog.id === "modal-driver-balance") {
      balanceRequest += 1;
      clearTimeout(cashoutTimer);
      stopCamera("cashout");
    }
  });
}
for (const button of all("[data-close]")) {
  button.addEventListener("click", () => {
    if (!operationPending) button.closest("dialog").close();
  });
}
$("btn-switch-role").addEventListener("click", () => selectRole("role-select"));
$("btn-server-settings").addEventListener("click", () => {
  if (radio) void radio.start();
  else restartConnection();
});
$("btn-choose-stop").addEventListener("click", () => {
  message("pin-message");
  showDialog("modal-pin");
});
$("btn-scan-exit").addEventListener("click", openExit);
$("btn-start-camera").addEventListener("click", () => void startCamera());
$("exit-code-form").addEventListener("submit", (event) => {
  event.preventDefault();
  void submitExit($("exit-code").value);
});
$("btn-confirm-early").addEventListener("click", () => void submitExit(pendingExitCode, true));
$("btn-passenger-history").addEventListener("click", () => void openHistory());
$("btn-driver-history").addEventListener("click", () => void openHistory());
$("btn-driver-balance").addEventListener("click", openBalance);
$("btn-cashout").addEventListener("click", beginCashout);
$("cashout-amount-form").addEventListener("submit", submitCashoutAmount);
$("btn-reopen-cashout-camera").addEventListener("click", () => void startCamera("cashout"));
$("btn-cancel-cashout").addEventListener("click", cancelCashout);
$("btn-cashout-done").addEventListener("click", () => {
  setCashoutStage("balance");
  refreshChangedBalance();
});
function startConnectionMonitoring() {
  document.addEventListener("visibilitychange", () => {
    if (document.hidden) {
      stopArrivalAlert();
      stopCamera();
      if ($("modal-driver-balance").open && cashoutStage === "loading") cancelCashout();
    } else {
      void checkConnection();
      render();
    }
  });
  setText("btn-server-settings", "Reconnect");
  if (radio) void radio.start();
  else {
    setText("connection-help", "Check that the Gabay server is running on this laptop.");
    restartConnection();
  }
  setInterval(() => {
    if (!document.hidden) void checkConnection();
  }, nativeApp ? 1000 : 2000);
}

selectRole(role);
if (nativeApp && window.gabayLaunch) {
  void window.gabayLaunch.then(startConnectionMonitoring);
} else {
  startConnectionMonitoring();
}
