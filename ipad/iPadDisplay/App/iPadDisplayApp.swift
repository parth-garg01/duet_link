// Application entry point.
//
// Two responsibilities beyond showing the UI: keeping the screen awake while
// streaming, and telling the session when the app goes to and from the
// background so the stream pauses instead of the connection dying.

import SwiftUI
import UIKit

@main
struct iPadDisplayApp: App {
    @StateObject private var session = SessionModel()
    @StateObject private var discovery = Discovery()
    @Environment(\.scenePhase) private var scenePhase

    var body: some Scene {
        WindowGroup {
            ContentView()
                .environmentObject(session)
                .environmentObject(discovery)
                .preferredColorScheme(.dark)
                .statusBarHidden(session.state == .streaming)
                .persistentSystemOverlays(session.state == .streaming ? .hidden : .automatic)
        }
        .onChange(of: scenePhase) { _, phase in
            switch phase {
            case .active:
                session.handleForegrounded()
                discovery.start()
            case .background:
                // Pause the stream but keep the control connection, so the
                // virtual display survives and windows are not shuffled back
                // to the laptop and out again.
                session.handleBackgrounded()
                discovery.stop()
            case .inactive:
                break
            @unknown default:
                break
            }
        }
    }
}

/// Keeps the display awake while a stream is running, and only then. Holding
/// the idle timer open all the time would drain the battery whenever the app
/// happened to be open.
struct IdleTimerModifier: ViewModifier {
    let disabled: Bool

    func body(content: Content) -> some View {
        content.onChange(of: disabled) { _, isDisabled in
            UIApplication.shared.isIdleTimerDisabled = isDisabled
        }
        .onDisappear {
            UIApplication.shared.isIdleTimerDisabled = false
        }
    }
}

extension View {
    func keepScreenAwake(_ disabled: Bool) -> some View {
        modifier(IdleTimerModifier(disabled: disabled))
    }
}
