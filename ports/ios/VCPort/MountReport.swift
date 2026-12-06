import Foundation

/// The only sentences the person sees for a save. The checks stay at the call site.
enum MountReport {
    static func saveFailure(_ failedLabels: [String]) -> String? {
        if failedLabels.isEmpty { return nil }
        let which = failedLabels.count == 1 ? failedLabels[0] : String(failedLabels.count)
        return "Not saved: \(which). Original unchanged."
    }

    /// Same sentence, with why when a picked file (USB drive, Files) refused
    /// the save. A write that stopped part-way never claims "unchanged".
    static func saveFailure(_ failedLabels: [String], outcome: ContainerSync.Outcome?) -> String? {
        guard let base = saveFailure(failedLabels) else { return nil }
        let which = failedLabels.count == 1 ? failedLabels[0] : String(failedLabels.count)
        switch outcome {
        case .driveMissing?:
            return "\(base) The drive or file is not reachable."
        case .changedElsewhere?:
            return "\(base) The file changed outside VC Port since it was opened, so it was not overwritten."
        case .partlyWritten?:
            return "Not saved: \(which). The write stopped part-way, so the file on the drive may hold only some of the changes."
        case .verifyFailed?:
            return "Not saved: \(which). The file on the drive did not read back the same as the app copy. Do not rely on it until a save works."
        default:
            return base
        }
    }

    static func dismount(label: String, remaining: Int, hadSource: Bool, saved: Bool) -> String {
        if hadSource && !saved { return "Dismounted \(label). Not saved." }
        if hadSource && saved {
            if remaining == 0 { return "Saved. Dismounted \(label)." }
            return "Saved. Dismounted \(label). \(remaining) still open."
        }
        if remaining == 0 { return "Dismounted \(label)." }
        return "Dismounted \(label). \(remaining) still open."
    }

    static func lockStatus(_ finishStatus: String, failedLabels: [String], outcome: ContainerSync.Outcome? = nil) -> String {
        guard let fail = saveFailure(failedLabels, outcome: outcome) else { return finishStatus }
        return "\(finishStatus) \(fail)"
    }
}
