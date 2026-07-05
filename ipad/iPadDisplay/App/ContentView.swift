// Top level view. Shows either the connection screen or the stream.

import SwiftUI

struct ContentView: View {
    @EnvironmentObject private var session: SessionModel
    @State private var showDiagnostics = false

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()

            if session.state == .streaming, let renderer = session.renderer {
                streamView(renderer: renderer)
            } else {
                ConnectionView()
            }
        }
        .keepScreenAwake(session.state == .streaming)
        .animation(.easeInOut(duration: 0.25), value: session.state)
    }

    private func streamView(renderer: MetalVideoRenderer) -> some View {
        ZStack(alignment: .topTrailing) {
            MetalVideoView(renderer: renderer, preferredFramesPerSecond: 60)
                .ignoresSafeArea()

            VStack(alignment: .trailing, spacing: 12) {
                // Deliberately unobtrusive. The point of the app is the picture,
                // so the controls stay out of the way until asked for.
                Button {
                    withAnimation { showDiagnostics.toggle() }
                } label: {
                    Image(systemName: showDiagnostics ? "chart.bar.fill" : "chart.bar")
                        .font(.title3)
                        .padding(10)
                        .background(.ultraThinMaterial, in: Circle())
                }
                .accessibilityLabel(showDiagnostics ? "Hide diagnostics" : "Show diagnostics")

                Button {
                    session.disconnect(reason: .normal)
                } label: {
                    Image(systemName: "xmark")
                        .font(.title3)
                        .padding(10)
                        .background(.ultraThinMaterial, in: Circle())
                }
                .accessibilityLabel("Disconnect")

                if showDiagnostics {
                    DiagnosticsPanel()
                        .transition(.move(edge: .trailing).combined(with: .opacity))
                }
            }
            .padding(20)
        }
    }
}

#Preview {
    ContentView()
        .environmentObject(SessionModel())
        .environmentObject(Discovery())
}
