import UIKit
import UniformTypeIdentifiers

/// One-shot pasteboard write for a generated password. Local only, expiring.
enum SensitivePaste {
    /// changeCount right after our own write; nil when nothing of ours is there.
    private static var ownChangeCount: Int?

    static func copyOnce(_ secret: String) {
        UIPasteboard.general.setItems(
            [[UTType.utf8PlainText.identifier: secret]],
            options: [
                .expirationDate: Date().addingTimeInterval(30),
                .localOnly: true
            ]
        )
        ownChangeCount = UIPasteboard.general.changeCount
    }

    static func forget() {
        UIPasteboard.general.setItems([])
        ownChangeCount = nil
    }

    /// True while the pasteboard still holds the password this app copied.
    static var holdsOwn: Bool {
        guard let own = ownChangeCount else { return false }
        return UIPasteboard.general.changeCount == own
    }

    /// Dismount, idle, screen lock and Wipe cached passwords (#60): clear the
    /// generated password now instead of at its 30-second expiry. Only our own
    /// item: anything copied since is left alone. Home keeps it (dismountOnLeave
    /// does not call this) so it can still be pasted into Notes.
    static func forgetOwn() {
        if holdsOwn {
            UIPasteboard.general.setItems([])
        }
        ownChangeCount = nil
    }

    /// The preview sheet records the count when it opens and calls this when it
    /// closes (#65). A copy made while the preview was in front can only have
    /// come from the preview (text and PDF selection is off, this is the
    /// backstop), so it is cleared.
    static func clearIfChanged(since count: Int) {
        if UIPasteboard.general.changeCount != count {
            UIPasteboard.general.setItems([])
        }
    }
}
