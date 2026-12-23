import Foundation
import Security

/// Face ID / Touch ID unlock is shelved. The old code is in git history. What
/// stays is the cleanup: an earlier build may have left factors in the
/// Keychain, and panic wipe and "Wipe cached passwords" must still erase them.
enum BiometricStore {
    static let service = "dev.shivampingale.vcport.volume-password"

    static func deleteAll() {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service
        ]
        SecItemDelete(query as CFDictionary)
    }
}
