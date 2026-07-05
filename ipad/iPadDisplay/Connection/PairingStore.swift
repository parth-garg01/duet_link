// Device identity and pairing secrets.
//
// The device id is generated once per install and is not derived from anything
// identifying about the hardware. identifierForVendor would change on reinstall
// and is shared across this vendor's apps; neither is wanted here.
//
// Pairing secrets go in the Keychain, not UserDefaults. A secret in
// UserDefaults sits in a plist that is readable from a file system backup.

import CryptoKit
import Foundation
import Security
import UIKit

enum PairingStore {
    private static let service = "com.ipaddisplay.pairing"
    private static let deviceIDKey = "device-id"

    /// Stable per install identifier, created on first use.
    static var deviceID: String {
        if let existing = readString(account: deviceIDKey) { return existing }
        let generated = UUID().uuidString
        _ = writeString(generated, account: deviceIDKey)
        return generated
    }

    static var deviceName: String {
        UIDevice.current.name
    }

    static func secret(forHost hostID: String) -> [UInt8]? {
        guard let data = read(account: "secret-\(hostID)") else { return nil }
        return [UInt8](data)
    }

    @discardableResult
    static func store(secret: [UInt8], forHost hostID: String) -> Bool {
        write(Data(secret), account: "secret-\(hostID)")
    }

    @discardableResult
    static func forget(hostID: String) -> Bool {
        delete(account: "secret-\(hostID)")
    }

    static func isPaired(withHost hostID: String) -> Bool {
        secret(forHost: hostID) != nil
    }

    /// Answers the host's challenge. The message binds the nonce to this
    /// device's identity, so one paired device cannot replay another's answer.
    static func authenticationResponse(nonce: [UInt8], deviceID: String,
                                       secret: [UInt8]) -> [UInt8] {
        var message = nonce
        message.append(contentsOf: Array(deviceID.utf8))

        let key = SymmetricKey(data: Data(secret))
        let mac = HMAC<SHA256>.authenticationCode(for: Data(message), using: key)
        return [UInt8](mac)
    }

    // MARK: - Keychain

    private static func read(account: String) -> Data? {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne,
        ]
        var result: CFTypeRef?
        guard SecItemCopyMatching(query as CFDictionary, &result) == errSecSuccess else {
            return nil
        }
        return result as? Data
    }

    private static func readString(account: String) -> String? {
        guard let data = read(account: account) else { return nil }
        return String(data: data, encoding: .utf8)
    }

    @discardableResult
    private static func write(_ data: Data, account: String) -> Bool {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
        ]

        let attributes: [String: Any] = [
            kSecValueData as String: data,
            // This device only, and only while unlocked. A pairing secret has
            // no business travelling to another device through a backup.
            kSecAttrAccessible as String: kSecAttrAccessibleWhenUnlockedThisDeviceOnly,
        ]

        let updated = SecItemUpdate(query as CFDictionary, attributes as CFDictionary)
        if updated == errSecSuccess { return true }
        if updated != errSecItemNotFound { return false }

        var insert = query
        insert.merge(attributes) { current, _ in current }
        return SecItemAdd(insert as CFDictionary, nil) == errSecSuccess
    }

    @discardableResult
    private static func writeString(_ value: String, account: String) -> Bool {
        guard let data = value.data(using: .utf8) else { return false }
        return write(data, account: account)
    }

    @discardableResult
    private static func delete(account: String) -> Bool {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
        ]
        let status = SecItemDelete(query as CFDictionary)
        return status == errSecSuccess || status == errSecItemNotFound
    }
}
