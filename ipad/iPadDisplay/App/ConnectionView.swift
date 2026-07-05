// Connection screen: discovery, pairing, and status.
//
// Error text here follows the plan's rule that an error should say what to try,
// not just that something failed.

import SwiftUI

struct ConnectionView: View {
    @EnvironmentObject private var session: SessionModel
    @EnvironmentObject private var discovery: Discovery

    var body: some View {
        VStack(spacing: 28) {
            header

            if session.awaitingPairingCode {
                pairingPrompt
            } else if session.state == .disconnected {
                hostList
            } else {
                connectingStatus
            }

            if let error = session.errorMessage {
                messageBox(text: error, systemImage: "exclamationmark.triangle.fill",
                           tint: .orange)
            }

            if !session.statusMessage.isEmpty {
                messageBox(text: session.statusMessage, systemImage: "info.circle.fill",
                           tint: .secondary)
            }

            Spacer()
        }
        .padding(40)
        .frame(maxWidth: 640)
        .onAppear { discovery.start() }
    }

    private var header: some View {
        VStack(spacing: 8) {
            Image(systemName: "display.2")
                .font(.system(size: 48, weight: .light))
                .foregroundStyle(.tint)
            Text("iPadDisplay")
                .font(.largeTitle.weight(.semibold))
            Text("Use this iPad as a second display for a Windows computer")
                .font(.subheadline)
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
        }
        .padding(.top, 40)
    }

    private var hostList: some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack {
                Text("Computers on this network")
                    .font(.headline)
                Spacer()
                if discovery.isBrowsing {
                    ProgressView().controlSize(.small)
                }
            }

            if let error = discovery.lastError {
                messageBox(text: error, systemImage: "wifi.exclamationmark", tint: .orange)
            } else if discovery.hosts.isEmpty {
                messageBox(
                    text: """
                        No computers found yet.

                        Check that the iPadDisplay app is running on Windows, that both \
                        devices are on the same Wi-Fi network, and that Windows Firewall \
                        is allowing it on private networks.
                        """,
                    systemImage: "magnifyingglass", tint: .secondary)
            } else {
                ForEach(discovery.hosts) { host in
                    hostRow(host)
                }
            }
        }
    }

    private func hostRow(_ host: DiscoveredHost) -> some View {
        Button {
            session.connect(to: host)
        } label: {
            HStack(spacing: 14) {
                Image(systemName: "laptopcomputer")
                    .font(.title2)
                    .foregroundStyle(.tint)
                    .frame(width: 36)

                VStack(alignment: .leading, spacing: 3) {
                    Text(host.name)
                        .font(.body.weight(.medium))
                        .foregroundStyle(.primary)

                    // The reason a host cannot be used is shown before the tap,
                    // not after a failed handshake.
                    if host.busy {
                        Text("Already has an iPad connected")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    } else if !host.driverInstalled {
                        Text("Display driver not installed")
                            .font(.caption)
                            .foregroundStyle(.orange)
                    } else if PairingStore.isPaired(withHost: host.id) {
                        Text("Paired")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    } else {
                        Text("Tap to pair")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                Spacer()

                Image(systemName: "chevron.right")
                    .font(.footnote.weight(.semibold))
                    .foregroundStyle(.tertiary)
            }
            .padding(16)
            .background(.thinMaterial, in: RoundedRectangle(cornerRadius: 14))
        }
        .buttonStyle(.plain)
        .disabled(host.busy)
        .opacity(host.busy ? 0.5 : 1)
        .accessibilityHint(host.busy ? "Unavailable, already in use" : "Connects to this computer")
    }

    private var pairingPrompt: some View {
        VStack(spacing: 18) {
            Text("Enter the pairing code")
                .font(.headline)
            Text("The code is shown on \(session.hostName).")
                .font(.subheadline)
                .foregroundStyle(.secondary)

            TextField("000000", text: $session.pairingCodeEntry)
                .textFieldStyle(.roundedBorder)
                .font(.system(.largeTitle, design: .monospaced))
                .multilineTextAlignment(.center)
                .keyboardType(.numberPad)
                .frame(maxWidth: 260)
                .onSubmit { session.submitPairingCode() }

            HStack(spacing: 12) {
                Button("Cancel") { session.disconnect(reason: .userCancelled) }
                    .buttonStyle(.bordered)
                Button("Pair") { session.submitPairingCode() }
                    .buttonStyle(.borderedProminent)
                    .disabled(session.pairingCodeEntry.count < 4)
            }
        }
        .padding(24)
        .background(.thinMaterial, in: RoundedRectangle(cornerRadius: 16))
    }

    private var connectingStatus: some View {
        VStack(spacing: 16) {
            ProgressView()
                .controlSize(.large)
            Text(session.state.rawValue)
                .font(.headline)
            if !session.hostName.isEmpty {
                Text(session.hostName)
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
            }
            Button("Cancel") { session.disconnect(reason: .userCancelled) }
                .buttonStyle(.bordered)
                .padding(.top, 8)
        }
        .padding(24)
    }

    private func messageBox(text: String, systemImage: String, tint: Color) -> some View {
        HStack(alignment: .top, spacing: 12) {
            Image(systemName: systemImage)
                .foregroundStyle(tint)
            Text(text)
                .font(.callout)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 0)
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(.thinMaterial, in: RoundedRectangle(cornerRadius: 12))
    }
}
