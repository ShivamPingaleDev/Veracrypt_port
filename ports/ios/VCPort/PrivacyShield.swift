import SwiftUI
import UIKit

/// Covers every window of a scene the moment it stops being active (#20).
///
/// iOS can take the app-switcher snapshot while the scene is only inactive,
/// before any background handler runs. The in-view PrivacyCover in
/// ContentView sits under presented sheets (the in-app preview is a sheet),
/// so this puts a separate window above all of the app's own windows,
/// sheets and alerts included, and takes it down only when the scene is
/// active again.
final class PrivacyShield {
    static let shared = PrivacyShield()

    private var covers: [ObjectIdentifier: UIWindow] = [:]
    private var installed = false

    var isCovering: Bool { !covers.isEmpty }

    func install() {
        guard !installed else { return }
        installed = true
        let center = NotificationCenter.default
        center.addObserver(forName: UIScene.willDeactivateNotification, object: nil, queue: .main) { [weak self] note in
            if let scene = note.object as? UIWindowScene { self?.cover(scene) }
        }
        center.addObserver(forName: UIScene.didEnterBackgroundNotification, object: nil, queue: .main) { [weak self] note in
            if let scene = note.object as? UIWindowScene { self?.cover(scene) }
        }
        center.addObserver(forName: UIScene.didActivateNotification, object: nil, queue: .main) { [weak self] note in
            if let scene = note.object as? UIWindowScene { self?.uncover(scene) }
        }
    }

    func cover(_ scene: UIWindowScene) {
        let key = ObjectIdentifier(scene)
        if covers[key] != nil { return }
        let window = UIWindow(windowScene: scene)
        window.windowLevel = .alert + 1
        let host = UIHostingController(rootView: PrivacyCover())
        window.rootViewController = host
        window.isHidden = false
        covers[key] = window
    }

    func uncover(_ scene: UIWindowScene) {
        guard let window = covers.removeValue(forKey: ObjectIdentifier(scene)) else { return }
        window.isHidden = true
        window.rootViewController = nil
    }
}
