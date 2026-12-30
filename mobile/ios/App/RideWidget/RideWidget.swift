import ActivityKit
import SwiftUI
import WidgetKit

private struct RideBanner: View {
    let name: String
    let distance: String
    let arrived: Bool

    var body: some View {
        HStack(spacing: 12) {
            Image(systemName: arrived ? "mappin.circle.fill" : "bus.fill")
                .font(.title2)
                .foregroundStyle(arrived ? Color.green : Color.teal)
            VStack(alignment: .leading, spacing: 3) {
                Text(name).font(.headline).lineLimit(1)
                Text(arrived ? "In arrival range" : "Gabay · 17B")
                    .font(.subheadline).foregroundStyle(.secondary)
            }
            Spacer()
            Text(distance).font(.title3.bold()).monospacedDigit().minimumScaleFactor(0.7)
        }
    }
}

@main
struct GabayRideWidget: Widget {
    var body: some WidgetConfiguration {
        ActivityConfiguration(for: GabayRideAttributes.self) { context in
            let distance = context.isStale ? nil : context.state.cm
            RideBanner(name: context.attributes.name,
                       distance: distance.map { "\($0) cm" } ?? "Signal lost",
                       arrived: distance != nil && context.state.arrived)
                .padding(16)
        } dynamicIsland: { context in
            let distance = context.isStale ? nil : context.state.cm
            let arrived = distance != nil && context.state.arrived
            return DynamicIsland {
                DynamicIslandExpandedRegion(.center) {
                    RideBanner(name: context.attributes.name,
                               distance: distance.map { "\($0) cm" } ?? "Signal lost",
                               arrived: arrived)
                }
            } compactLeading: {
                Image(systemName: arrived ? "mappin.circle.fill" : "bus.fill")
                    .foregroundStyle(arrived ? Color.green : Color.teal)
            } compactTrailing: {
                Text(distance.map { "\($0) cm" } ?? "—").monospacedDigit()
            } minimal: {
                Image(systemName: arrived ? "mappin.circle.fill" : "bus.fill")
            }
        }
    }
}
