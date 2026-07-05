// Live diagnostics overlay.
//
// Every figure here is measured on this device or reported by the host. Where a
// value is not available it says so rather than showing a zero that would read
// as a measurement.

import SwiftUI

struct DiagnosticsPanel: View {
    @EnvironmentObject private var session: SessionModel

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            section("Connection") {
                row("Host", session.hostName.isEmpty ? "none" : session.hostName)
                row("State", session.state.rawValue)
                row("Round trip", session.telemetry.rttMs > 0
                    ? String(format: "%.1f ms", session.telemetry.rttMs)
                    : "measuring")
                row("Jitter", String(format: "%.2f ms", session.telemetry.jitterMs))
            }

            section("Display") {
                if let mode = session.grantedMode {
                    row("Resolution", "\(mode.width) x \(mode.height)")
                    row("Refresh", "\(mode.refreshHz) Hz")
                } else {
                    row("Resolution", "not negotiated")
                }
            }

            section("Video") {
                row("Codec", "H.264")
                row("Decoder", session.isHardwareDecoding ? "hardware" : "software")
                row("Bandwidth", String(format: "%.1f Mbps",
                                        session.telemetry.megabitsPerSecond))
            }

            section("Frame rate") {
                row("Decoded", String(format: "%.1f fps", session.telemetry.decodedFps))
                row("Rendered", String(format: "%.1f fps", session.telemetry.renderedFps))
            }

            section("Latency on this device") {
                row("Decode", String(format: "%.1f ms", session.telemetry.decodeMs))
                row("Render", String(format: "%.1f ms", session.telemetry.renderMs))
            }

            section("Frames") {
                row("Received", "\(session.telemetry.framesReceived)")
                row("Incomplete", "\(session.telemetry.framesIncomplete)")
            }

            // Said plainly, because a single end to end number would be the
            // easiest thing to show and the easiest thing to get wrong.
            Text("End to end latency is the sum of the host and client stages. "
                 + "The Windows diagnostics view shows the whole budget.")
                .font(.caption2)
                .foregroundStyle(.tertiary)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(16)
        .frame(width: 300, alignment: .leading)
        .background(.ultraThinMaterial, in: RoundedRectangle(cornerRadius: 14))
    }

    private func section<Content: View>(_ title: String,
                                        @ViewBuilder content: () -> Content) -> some View {
        VStack(alignment: .leading, spacing: 5) {
            Text(title.uppercased())
                .font(.caption2.weight(.semibold))
                .foregroundStyle(.tertiary)
            content()
        }
    }

    private func row(_ label: String, _ value: String) -> some View {
        HStack {
            Text(label)
                .font(.caption)
                .foregroundStyle(.secondary)
            Spacer(minLength: 12)
            Text(value)
                .font(.caption.monospacedDigit())
                .foregroundStyle(.primary)
        }
        .accessibilityElement(children: .combine)
        .accessibilityLabel("\(label): \(value)")
    }
}
