import Foundation

// BLE can split a JSON line at any byte, even in the middle of a UTF-8 character.
struct RideLineDecoder {
    private var buffer = Data()
    private var discard = false

    mutating func feed(_ data: Data) -> [String] {
        var lines = [String]()
        for byte in data {
            if byte == 10 {
                if !discard && !buffer.isEmpty, let line = String(data: buffer, encoding: .utf8) {
                    lines.append(line)
                }
                buffer.removeAll(keepingCapacity: true)
                discard = false
            } else if buffer.count >= 4096 {
                discard = true
            } else if !discard {
                buffer.append(byte)
            }
        }
        return lines
    }
}

struct RideReading: Equatable {
    let cm: Int
    let arrived: Bool
}

struct RidePacket: Decodable {
    let type: String
    let source: String?
    let b1: Int?
    let b2: Int?
    let a1: Bool?
    let a2: Bool?
    let session_id: String?

    var completedSession: String? {
        type == "completed" ? session_id : nil
    }

    func reading(for beacon: String) -> RideReading? {
        guard type == "range", source == "device" else { return nil }
        let range: Int?
        let confirmed: Bool?
        switch beacon {
        case "BEACON01": (range, confirmed) = (b1, a1)
        case "BEACON02": (range, confirmed) = (b2, a2)
        default: return nil
        }
        guard let cm = range, cm > 0 else { return nil }
        return RideReading(cm: cm, arrived: confirmed == true && (1...10).contains(cm))
    }
}
