import ActivityKit
import UIKit
import UserNotifications

// CoreBluetooth delivers the ride stream on the main queue even while the web view sleeps.
final class RideMonitor {
    private struct Stop: Codable, Equatable {
        let beacon: String
        let name: String
        let sessionID: String
        let expiresAt: Date
    }

    private let rideKey = "Gabay.ActiveStop"
    private let alertKey = "Gabay.Arrival"
    private let notifications = UNUserNotificationCenter.current()
    private var stop: Stop?
    var sessionID: String? { stop?.sessionID }
    private var reading: RideReading?
    private var signalTimeout: DispatchWorkItem?
    private var lastUpdate = Date.distantPast
    private var notified = false

    init() {
        if let data = UserDefaults.standard.data(forKey: rideKey),
           let saved = try? JSONDecoder().decode(Stop.self, from: data), saved.expiresAt > Date() {
            stop = saved
        }
        if #available(iOS 16.2, *) {
            for activity in Activity<GabayRideAttributes>.activities {
                if activity.attributes.sessionID == stop?.sessionID && activity.attributes.beacon == stop?.beacon {
                    notified = activity.content.state.arrived
                } else {
                    Task { await activity.end(nil, dismissalPolicy: .immediate) }
                }
            }
        }
    }

    func select(beacon: String, name: String, sessionID: String) {
        if stop?.beacon == beacon && stop?.sessionID == sessionID && stop?.name == name {
            becameActive()
            return
        }
        signalTimeout?.cancel()
        reading = nil
        clearAlert()
        if #available(iOS 16.2, *) {
            for activity in Activity<GabayRideAttributes>.activities {
                Task { await activity.end(nil, dismissalPolicy: .immediate) }
            }
        }
        stop = nil
        UserDefaults.standard.removeObject(forKey: rideKey)
        guard !beacon.isEmpty else { return }
        stop = Stop(beacon: beacon, name: name, sessionID: sessionID,
                    expiresAt: Date().addingTimeInterval(8 * 3600))
        UserDefaults.standard.set(try? JSONEncoder().encode(stop), forKey: rideKey)
        becameActive()
        notifications.requestAuthorization(options: [.alert, .sound]) { _, _ in }
    }

    func becameActive() {
        guard let stop = stop, UIApplication.shared.applicationState == .active else { return }
        if #available(iOS 16.2, *), ActivityAuthorizationInfo().areActivitiesEnabled,
           !Activity<GabayRideAttributes>.activities.contains(where: {
               $0.attributes.sessionID == stop.sessionID && $0.attributes.beacon == stop.beacon
           }) {
            let attributes = GabayRideAttributes(name: stop.name, beacon: stop.beacon, sessionID: stop.sessionID)
            do {
                _ = try Activity.request(attributes: attributes, content: content(), pushType: nil)
            } catch {
                NSLog("Gabay could not start the ride activity: %@", error.localizedDescription)
            }
        }
    }

    func receive(_ packet: RidePacket) {
        guard let stop = stop else { return }
        if packet.completedSession == stop.sessionID || stop.expiresAt <= Date() {
            select(beacon: "", name: "", sessionID: "")
            return
        }
        guard packet.type == "range" else { return }
        guard let next = packet.reading(for: stop.beacon) else {
            signalLost()
            return
        }
        let previous = reading
        reading = next
        signalTimeout?.cancel()
        let timeout = DispatchWorkItem { [weak self] in self?.signalLost() }
        signalTimeout = timeout
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.5, execute: timeout)

        if next.arrived && !notified && UIApplication.shared.applicationState != .active {
            let alert = UNMutableNotificationContent()
            alert.title = "In arrival range"
            alert.body = "\(stop.name) is \(next.cm) cm away."
            alert.sound = .default
            notifications.add(UNNotificationRequest(identifier: alertKey, content: alert, trigger: nil)) { error in
                if let error = error { NSLog("Gabay arrival alert: %@", error.localizedDescription) }
            }
            notified = true
        } else if !next.arrived && notified {
            clearAlert()
        }
        // Update on arrival transitions immediately, throttle noisy distance changes.
        let elapsed = Date().timeIntervalSince(lastUpdate)
        if previous?.arrived != next.arrived || elapsed >= (previous == next ? 1.0 : 0.5) {
            updateActivity()
        }
    }

    func signalLost() {
        signalTimeout?.cancel()
        signalTimeout = nil
        guard reading != nil || notified else { return }
        reading = nil
        clearAlert()
        updateActivity()
    }

    private func clearAlert() {
        notified = false
        notifications.removePendingNotificationRequests(withIdentifiers: [alertKey])
        notifications.removeDeliveredNotifications(withIdentifiers: [alertKey])
    }

    @available(iOS 16.2, *)
    private func content() -> ActivityContent<GabayRideAttributes.ContentState> {
        let state = GabayRideAttributes.ContentState(cm: reading?.cm, arrived: reading?.arrived == true)
        // If iOS suspends us before the timeout, the system can still mark the widget stale.
        return ActivityContent(state: state, staleDate: reading == nil ? nil : Date().addingTimeInterval(1.5))
    }

    private func updateActivity() {
        lastUpdate = Date()
        if #available(iOS 16.2, *), let stop = stop {
            let value = content()
            for activity in Activity<GabayRideAttributes>.activities
            where activity.attributes.sessionID == stop.sessionID && activity.attributes.beacon == stop.beacon {
                Task { await activity.update(value) }
            }
        }
    }
}
