import Foundation
import LocalAuthentication
import Security

/// Keychain copy of one volume's factors, released by Face ID, Touch ID, or the
/// device passcode. The face is not the VeraCrypt password. FOSS leaves this off.
enum BiometricStore {
    static let service = "dev.shivampingale.vcport.volume-password"

    static var isAvailable: Bool {
        let context = LAContext()
        var error: NSError?
        return context.canEvaluatePolicy(.deviceOwnerAuthentication, error: &error)
    }

    /// Face ID, Touch ID, or device passcode. Used on Create volume and Open volume.
    static func confirm(reason: String, done: @escaping (Bool) -> Void) {
        let context = LAContext()
        var error: NSError?
        guard context.canEvaluatePolicy(.deviceOwnerAuthentication, error: &error) else {
            DispatchQueue.main.async { done(false) }
            return
        }
        context.evaluatePolicy(.deviceOwnerAuthentication, localizedReason: reason) { ok, _ in
            DispatchQueue.main.async { done(ok) }
        }
    }

    static func hasFactors(for path: String) -> Bool {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: path,
            kSecReturnData as String: false
        ]
        return SecItemCopyMatching(query as CFDictionary, nil) == errSecSuccess ||
            SecItemCopyMatching(query as CFDictionary, nil) == errSecInteractionNotAllowed
    }

    static func store(path: String, bundle: FactorBundle) -> Bool {
        delete(path: path)
        var error: Unmanaged<CFError>?
        // #48: current biometric set only. .userPresence let the device
        // passcode release the factors and survived a newly enrolled face or
        // finger; .biometryCurrentSet is invalidated by any enrollment change.
        guard let access = SecAccessControlCreateWithFlags(
            nil,
            kSecAttrAccessibleWhenUnlockedThisDeviceOnly,
            .biometryCurrentSet,
            &error
        ) else { return false }
        let payload = FactorCodec.encode(bundle)
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: path,
            kSecValueData as String: payload,
            kSecAttrAccessControl as String: access
        ]
        return SecItemAdd(query as CFDictionary, nil) == errSecSuccess
    }

    static func load(path: String) -> FactorBundle? {
        let context = LAContext()
        context.localizedReason = "Unlock with Face ID or Touch ID"
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: path,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne,
            kSecUseAuthenticationContext as String: context
        ]
        var result: AnyObject?
        let status = SecItemCopyMatching(query as CFDictionary, &result)
        guard status == errSecSuccess, let data = result as? Data else { return nil }
        return FactorCodec.decode(data)
    }

    static func delete(path: String) {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: path
        ]
        SecItemDelete(query as CFDictionary)
    }

    static func deleteAll() {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service
        ]
        SecItemDelete(query as CFDictionary)
    }
}
