// Bonjour discovery of iPadDisplay hosts on the local network.
//
// The Windows side runs its own mDNS responder because Windows has no general
// purpose one an application can register with. It advertises standard DNS-SD
// records, so NWBrowser finds it with no special handling here.
//
// Requires NSLocalNetworkUsageDescription and NSBonjourServices in Info.plist.
// Without them iOS silently returns no results, which looks exactly like the
// host not being on the network.

import Foundation
import Network

struct DiscoveredHost: Identifiable, Equatable {
    let id: String
    let name: String
    let endpoint: NWEndpoint

    /// From the TXT record. The host advertises whether the display driver is
    /// installed so the iPad can warn before connecting rather than after.
    var driverInstalled: Bool
    var busy: Bool
    var protocolVersion: UInt16
    var mediaPort: UInt16

    static func == (lhs: DiscoveredHost, rhs: DiscoveredHost) -> Bool { lhs.id == rhs.id }
}

@MainActor
final class Discovery: ObservableObject {
    @Published private(set) var hosts: [DiscoveredHost] = []
    @Published private(set) var isBrowsing = false
    @Published private(set) var lastError: String?

    private var browser: NWBrowser?

    func start() {
        guard browser == nil else { return }

        let parameters = NWParameters()
        parameters.includePeerToPeer = false  // the host is on Wi-Fi, not AWDL

        let descriptor = NWBrowser.Descriptor.bonjourWithTXTRecord(
            type: ProtocolVersion.serviceType, domain: nil)
        let newBrowser = NWBrowser(for: descriptor, using: parameters)

        newBrowser.stateUpdateHandler = { [weak self] state in
            Task { @MainActor in
                switch state {
                case .ready:
                    self?.isBrowsing = true
                    self?.lastError = nil
                case .failed(let error):
                    self?.isBrowsing = false
                    // Almost always a missing local network permission, so say
                    // that rather than printing the raw error.
                    self?.lastError = """
                        Cannot search the local network: \(error.localizedDescription)
                        Check that Local Network access is allowed for iPadDisplay in Settings.
                        """
                case .cancelled:
                    self?.isBrowsing = false
                default:
                    break
                }
            }
        }

        newBrowser.browseResultsChangedHandler = { [weak self] results, _ in
            Task { @MainActor in
                self?.updateHosts(from: results)
            }
        }

        browser = newBrowser
        newBrowser.start(queue: .main)
    }

    func stop() {
        browser?.cancel()
        browser = nil
        isBrowsing = false
        hosts = []
    }

    private func updateHosts(from results: Set<NWBrowser.Result>) {
        var found: [DiscoveredHost] = []

        for result in results {
            guard case let .service(name, _, _, _) = result.endpoint else { continue }

            var driverInstalled = false
            var busy = false
            var version = ProtocolVersion.current
            var mediaPort = ProtocolVersion.defaultMediaPort

            if case let .bonjour(txtRecord) = result.metadata {
                driverInstalled = txtRecord["driver"] == "ok"
                busy = txtRecord["busy"] == "1"
                if let raw = txtRecord["proto"], let parsed = UInt16(raw) { version = parsed }
                if let raw = txtRecord["mediaport"], let parsed = UInt16(raw) { mediaPort = parsed }
            }

            found.append(DiscoveredHost(id: name, name: name, endpoint: result.endpoint,
                                        driverInstalled: driverInstalled, busy: busy,
                                        protocolVersion: version, mediaPort: mediaPort))
        }

        hosts = found.sorted { $0.name < $1.name }
    }
}
