import Foundation

/// Issues #74 and #35: a name shown in a folder listing is one entry, never
/// a path. A crafted FAT long name or exFAT name can hold "/", "\" or be
/// ".."; joined after the current folder it would walk to a different entry
/// inside the volume, or out of the app's temporary folder on the device.
/// Every action builds its in-volume path with `join`, which refuses such a
/// name instead. Android twin: EntryName.kt.
enum EntryName {
    static let refused =
        "VC Port will not act on this entry: its stored name holds a slash, a backslash, or is . or .., so it could point at a different file. Repair the volume with a desktop disk checker."

    /// True when `name` is exactly one component VC Port may act on: not
    /// empty, not "." or "..", and free of "/", "\" and control characters
    /// (FAT and exFAT forbid all of them, so only a crafted entry has one).
    static func isSafe(_ name: String) -> Bool {
        if name.isEmpty || name == "." || name == ".." { return false }
        return !name.unicodeScalars.contains { $0 == "/" || $0 == "\\" || $0.value < 0x20 || $0.value == 0x7F }
    }

    /// In-volume path of `name` inside `dir`, or nil when the name is not one safe component.
    static func join(_ dir: String, _ name: String) -> String? {
        guard isSafe(name) else { return nil }
        return dir.isEmpty ? name : "\(dir)/\(name)"
    }

    /// Parent of an in-volume folder path ("" is the root).
    static func parent(_ dir: String) -> String {
        guard let slash = dir.lastIndex(of: "/") else { return "" }
        return String(dir[..<slash])
    }

    /// #35: a plaintext temp copy lives in its own random folder under the
    /// app's temporary folder. Only a safe name is used as the file name (so
    /// the receiving app sees it); anything else becomes "file".
    static func tempCopy(named name: String, in root: URL = FileManager.default.temporaryDirectory) -> URL {
        let dir = root.appendingPathComponent("vc-out-\(UUID().uuidString)", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent(isSafe(name) ? name : "file")
    }
}
