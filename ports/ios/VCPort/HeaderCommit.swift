import Foundation

/// Issues #44 and #64, same rules as Android's HeaderCommit.kt: a header
/// tool says it worked only when the person's file has the new header, and
/// a remembered unlock secret is used only for the container it unlocked.
enum HeaderCommit {
    enum Result: Equatable {
        /// Native rewrite worked and the app copy was saved to the picked file.
        case saved
        /// Native rewrite went straight to the file (app-owned, no pick).
        case direct
        /// Native rewrite failed. Nothing changed (vc_mobile rolls back).
        case nativeFailed
        /// Native rewrite worked on the copy, but the save to the file failed.
        case notSaved(ContainerSync.Outcome)

        var succeeded: Bool { self == .saved || self == .direct }
    }

    static func result(nativeRc: Int32, needsWriteBack: Bool, save: ContainerSync.Outcome?) -> Result {
        if nativeRc != 0 { return .nativeFailed }
        if !needsWriteBack { return .direct }
        guard let save else { return .notSaved(.failed) }
        return save.saved ? .saved : .notSaved(save)
    }

    static func notSaved(_ outcome: ContainerSync.Outcome) -> String {
        switch outcome {
        case .driveMissing:
            return "Header not changed: the drive or file is not reachable. Your file is unchanged and still opens with the old password and keyfiles."
        case .changedElsewhere:
            return "Header not changed: the file changed outside VC Port since it was opened. Your file is unchanged and still opens with the old password and keyfiles."
        case .partlyWritten, .verifyFailed:
            return "Header not changed: the write to your file stopped part-way or did not read back. Open it with the old password and keyfiles; if that fails, try the new ones."
        default:
            return "Header not changed: VC Port could not write to your file. Your file is unchanged and still opens with the old password and keyfiles."
        }
    }

    /// #64: the remembered secret belongs to the container it unlocked.
    static func secretApplies(rememberedFor: String, selected: String) -> Bool {
        !rememberedFor.isEmpty && rememberedFor == selected
    }

    static func key(_ url: URL?) -> String {
        url?.standardizedFileURL.path ?? ""
    }
}
