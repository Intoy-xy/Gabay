import ActivityKit

@available(iOS 16.2, *)
struct GabayRideAttributes: ActivityAttributes {
    struct ContentState: Codable, Hashable {
        let cm: Int?
        let arrived: Bool
    }

    let name: String
    let beacon: String
    let sessionID: String
}
