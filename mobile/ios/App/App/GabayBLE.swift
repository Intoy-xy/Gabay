import Foundation
import UIKit
import Capacitor
import CoreBluetooth

final class GabayViewController: CAPBridgeViewController {
    override func capacitorDidLoad() {
        super.capacitorDidLoad()
        bridge?.registerPluginInstance(GabayBLE())
    }
}

@objc(GabayBLE)
public final class GabayBLE: CAPPlugin, CAPBridgedPlugin {
    public let identifier = "GabayBLE"
    public let jsName = "GabayBLE"
    public let pluginMethods: [CAPPluginMethod] = [
        CAPPluginMethod(name: "start", returnType: CAPPluginReturnPromise),
        CAPPluginMethod(name: "send", returnType: CAPPluginReturnPromise),
        CAPPluginMethod(name: "trackRide", returnType: CAPPluginReturnPromise)
    ]

    @objc func start(_ call: CAPPluginCall) {
        DispatchQueue.main.async {
            let link = GabayLink.shared
            link.events = { [weak self] event, payload in
                self?.notifyListeners(event, data: payload)
            }
            link.start()
            call.resolve(["status": link.status])
        }
    }

    @objc func send(_ call: CAPPluginCall) {
        guard let message = call.getString("message"), !message.isEmpty,
              !message.contains("\n"), !message.contains("\r"), message.utf8.count <= 1024 else {
            call.reject("Expected a single Gabay message up to 1,024 bytes.")
            return
        }
        DispatchQueue.main.async {
            if GabayLink.shared.enqueue(message) {
                call.resolve()
            } else {
                call.reject("Bluetooth is disconnected or busy.")
            }
        }
    }

    @objc func trackRide(_ call: CAPPluginCall) {
        let beacon = call.getString("beacon") ?? ""
        let session = call.getString("sessionId") ?? ""
        let name = call.getString("name") ?? ""
        guard beacon.isEmpty || (["BEACON01", "BEACON02"].contains(beacon) &&
                                 !session.isEmpty && !name.isEmpty) else {
            call.reject("The stop and session are required for an arrival alert.")
            return
        }
        DispatchQueue.main.async {
            let link = GabayLink.shared
            link.ride.select(beacon: beacon, name: name, sessionID: session)
            link.scheduleResume()
            call.resolve()
        }
    }
}

// Keep BLE and ActivityKit independent of WKWebView, which iOS can suspend on lock.
final class GabayLink: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    static let shared = GabayLink()
    static let restorationID = "Gabay.RideCentral"
    private let serviceID = CBUUID(string: "6e400001-b5a3-f393-e0a9-e50e24dcca9e")
    private let receiveID = CBUUID(string: "6e400002-b5a3-f393-e0a9-e50e24dcca9e")
    private let transmitID = CBUUID(string: "6e400003-b5a3-f393-e0a9-e50e24dcca9e")
    let ride = RideMonitor()
    var events: ((String, [String: Any]) -> Void)?
    private(set) var status = "scanning"
    private var central: CBCentralManager?
    private var vehicle: CBPeripheral?
    private var receive: CBCharacteristic?
    private var transmit: CBCharacteristic?
    private var decoder = RideLineDecoder()
    private var writes = [Data]()
    private var deadline: DispatchWorkItem?
    private var retry: DispatchWorkItem?
    private var resumeTimeout: DispatchWorkItem?

    func start() {
        if central == nil {
            central = CBCentralManager(delegate: self, queue: .main, options: [
                CBCentralManagerOptionRestoreIdentifierKey: Self.restorationID,
                CBCentralManagerOptionShowPowerAlertKey: true
            ])
        } else if let central = central {
            centralManagerDidUpdateState(central)
        }
        events?("connection", ["status": status])
    }

    private func report(_ next: String) {
        guard status != next else { return }
        status = next
        events?("connection", ["status": next])
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn:
            if let vehicle = vehicle {
                if vehicle.state == .connected && receive == nil && transmit == nil {
                    discover(vehicle)
                }
            } else {
                scan()
            }
        case .unauthorized: reset("denied")
        case .unsupported: reset("unsupported")
        case .poweredOff: reset("bluetooth_off")
        default: reset("disconnected")
        }
    }

    func centralManager(_ central: CBCentralManager, willRestoreState dict: [String: Any]) {
        guard let prior = dict[CBCentralManagerRestoredStatePeripheralsKey] as? [CBPeripheral],
              let restored = prior.first else { return }
        vehicle = restored
        restored.delegate = self
        report("connecting")
        armTimeout(restored)
    }

    private func scan() {
        guard let central = central, central.state == .poweredOn, vehicle == nil else { return }
        retry?.cancel()
        retry = nil
        report("scanning")
        if !central.isScanning {
            // Service filtering is required for background discovery on older iPhones.
            central.scanForPeripherals(withServices: [serviceID], options: nil)
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        guard vehicle == nil, central.state == .poweredOn else { return }
        if let name = advertisementData[CBAdvertisementDataLocalNameKey] as? String,
           !name.hasPrefix("Gabay") { return }
        central.stopScan()
        vehicle = peripheral
        peripheral.delegate = self
        report("connecting")
        armTimeout(peripheral)
        central.connect(peripheral, options: nil)
    }

    private func armTimeout(_ peripheral: CBPeripheral) {
        deadline?.cancel()
        let timeout = DispatchWorkItem { [weak self, weak peripheral] in
            guard let self = self, let peripheral = peripheral, self.vehicle === peripheral else { return }
            self.disconnect(peripheral)
        }
        deadline = timeout
        DispatchQueue.main.asyncAfter(deadline: .now() + 12, execute: timeout)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        guard peripheral === vehicle else { return }
        discover(peripheral)
    }

    private func discover(_ peripheral: CBPeripheral) {
        armTimeout(peripheral)
        peripheral.discoverServices([serviceID])
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard peripheral === vehicle else { return }
        guard error == nil, let service = peripheral.services?.first(where: { $0.uuid == serviceID }) else {
            disconnect(peripheral)
            return
        }
        peripheral.discoverCharacteristics([receiveID, transmitID], for: service)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        guard peripheral === vehicle, service.uuid == serviceID else { return }
        guard error == nil, let characteristics = service.characteristics,
              let rx = characteristics.first(where: { $0.uuid == receiveID && $0.properties.contains(.write) }),
              let tx = characteristics.first(where: { $0.uuid == transmitID && $0.properties.contains(.notify) }) else {
            disconnect(peripheral)
            return
        }
        receive = rx
        transmit = tx
        peripheral.setNotifyValue(true, for: tx)
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateNotificationStateFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard peripheral === vehicle, characteristic === transmit else { return }
        guard error == nil, characteristic.isNotifying else {
            disconnect(peripheral)
            return
        }
        deadline?.cancel()
        deadline = nil
        // A reconnection can occur while iOS has the web view suspended.
        report("connected")
        resumeRide()
    }

    private func resumeRide() {
        guard let session = ride.sessionID, let escaped = session.addingPercentEncoding(withAllowedCharacters: .alphanumerics.union(CharacterSet(charactersIn: "_-"))) else { return }
        let request: [String: Any] = ["id": 2147483647, "path": "/api/passenger/ride?session_id=" + escaped]
        if let data = try? JSONSerialization.data(withJSONObject: request, options: [.withoutEscapingSlashes]),
           let line = String(data: data, encoding: .utf8) {
            _ = enqueue(line)
        }
        scheduleResume(after: 6)
    }

    // Reattach the phone to its ride after an onboard server restart. Active
    // web views already reconcile their own sessions through the normal API.
    func scheduleResume(after delay: TimeInterval = 4) {
        resumeTimeout?.cancel()
        resumeTimeout = nil
        guard status == "connected", ride.sessionID != nil else { return }
        let timeout = DispatchWorkItem { [weak self] in
            guard let self = self else { return }
            if UIApplication.shared.applicationState == .active {
                self.scheduleResume()
            } else {
                self.resumeRide()
            }
        }
        resumeTimeout = timeout
        DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: timeout)
    }

    func enqueue(_ message: String) -> Bool {
        guard status == "connected", let peripheral = vehicle, peripheral.state == .connected,
              let characteristic = receive, writes.count < 100 else { return false }
        let wasEmpty = writes.isEmpty
        let bytes = Data((message + "\n").utf8)
        for start in stride(from: 0, to: bytes.count, by: 20) {
            writes.append(bytes.subdata(in: start..<min(start + 20, bytes.count)))
        }
        if wasEmpty { peripheral.writeValue(writes[0], for: characteristic, type: .withResponse) }
        return true
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic, error: Error?) {
        guard peripheral === vehicle, characteristic === receive, !writes.isEmpty else { return }
        guard error == nil else {
            disconnect(peripheral)
            return
        }
        writes.removeFirst()
        if let next = writes.first { peripheral.writeValue(next, for: characteristic, type: .withResponse) }
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
        guard peripheral === vehicle, characteristic === transmit else { return }
        guard error == nil, let bytes = characteristic.value else {
            disconnect(peripheral)
            return
        }
        for line in decoder.feed(bytes) {
            if let packet = try? JSONDecoder().decode(RidePacket.self, from: Data(line.utf8)) {
                ride.receive(packet)
                if packet.type == "range" || packet.completedSession != nil { scheduleResume() }
            }
            events?("packet", ["message": line])
        }
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        if peripheral === vehicle { retryScan() }
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral,
                        error: Error?) {
        if peripheral === vehicle { retryScan() }
    }

    private func disconnect(_ peripheral: CBPeripheral) {
        central?.cancelPeripheralConnection(peripheral)
        retryScan()
    }

    private func reset(_ reason: String) {
        deadline?.cancel()
        retry?.cancel()
        vehicle?.delegate = nil
        vehicle = nil
        receive = nil
        transmit = nil
        decoder = RideLineDecoder()
        writes.removeAll()
        resumeTimeout?.cancel()
        ride.signalLost()
        report(reason)
    }

    private func retryScan() {
        reset("disconnected")
        let task = DispatchWorkItem { [weak self] in self?.scan() }
        retry = task
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.5, execute: task)
    }
}
