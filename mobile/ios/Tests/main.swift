import Foundation

func decode(_ line: String) -> RidePacket {
    try! JSONDecoder().decode(RidePacket.self, from: Data(line.utf8))
}

var decoder = RideLineDecoder()
let sample = #"{"type":"range","source":"device","b1":11,"b2":9,"a1":false,"a2":true}"#
let stream = Data((sample + "\n" + #"{"type":"reply","label":"Osmeña"}"# + "\n").utf8)
var messages: [String] = []
for byte in stream {
    messages += decoder.feed(Data([byte]))
}
precondition(messages == [sample, #"{"type":"reply","label":"Osmeña"}"#])
precondition(decoder.feed(Data((String(repeating: "x", count: 4097) + sample + "\n" + sample + "\n").utf8)) == [sample])
let range = decode(sample)
precondition(range.reading(for: "BEACON01") == RideReading(cm: 11, arrived: false))
precondition(range.reading(for: "BEACON02") == RideReading(cm: 9, arrived: true))
precondition(range.reading(for: "other") == nil)
for cm in [-1, 0, 1, 10, 11, 150] {
    let parsed = decode(#"{"type":"range","source":"device","b1":\#(cm),"a1":true}"#)
    precondition((parsed.reading(for: "BEACON01")?.arrived == true) == (1...10).contains(cm))
}
precondition(decode(#"{"type":"range","source":"device","b1":5,"a1":false}"#).reading(for: "BEACON01")?.arrived == false)
precondition(decode(#"{"type":"range","source":"simulated","b1":8,"a1":true}"#).reading(for: "BEACON01") == nil)
precondition(decode(#"{"type":"range","source":"unavailable","b2":10,"a2":true}"#).reading(for: "BEACON02") == nil)
precondition(decode(#"{"type":"completed","session_id":"p1"}"#).completedSession == "p1")
print("Gabay BLE line framing, registered stops, stale range and arrival checks passed.")
