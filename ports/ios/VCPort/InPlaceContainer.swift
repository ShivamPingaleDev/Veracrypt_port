import Foundation

/// A picked container read where it is, read-only, without a copy in app
/// storage. The native side holds the descriptor and hands out a private path
/// (shared/vc_inplace.h) that only a read-only open accepts. Kotlin twin:
/// InPlace.
enum InPlaceContainer {
    private static let prefix = "/vcport-inplace/"
    /// The selected container's path until it is opened or dropped. Main thread only.
    private static var pending: URL?

    static let hint =
        "A container too big for app storage opens read-only from its own file, without a copy. " +
        "Tick Read-only before you choose one to skip the copy for any size."

    static func isInPlace(_ url: URL?) -> Bool {
        url?.path.hasPrefix(prefix) ?? false
    }

    /// Path that reads `source` where it is, or nil when it cannot be. Off the
    /// main thread: iCloud may have to fetch the file first.
    static func open(_ source: URL) -> URL? {
        var opened: URL?
        var error: NSError?
        NSFileCoordinator(filePresenter: nil).coordinate(readingItemAt: source, options: [.withoutChanges], error: &error) { url in
            let fd = Darwin.open(url.path, O_RDONLY | O_CLOEXEC)
            guard fd >= 0 else { return }
            defer { Darwin.close(fd) }
            var path = [CChar](repeating: 0, count: 64)
            guard vc_inplace_add(fd, &path, path.count) == 0 else { return }
            opened = URL(fileURLWithPath: String(cString: path))
        }
        return opened
    }

    /// Remember `url` as the selected container, dropping the one before it.
    static func select(_ url: URL) {
        release()
        pending = url
    }

    /// Drop the selected path. A volume opened from it keeps its own descriptor.
    static func release() {
        if let pending { drop(pending) }
        pending = nil
    }

    static func drop(_ url: URL) {
        vc_inplace_remove(url.path)
    }

    /// Can `url` be opened now: an app copy that exists, or a live in-place path.
    static func usable(_ url: URL) -> Bool {
        isInPlace(url) ? vc_inplace_ready(url.path) != 0 : FileManager.default.isReadableFile(atPath: url.path)
    }

    static func selected(_ label: String, tooBig: Bool) -> String {
        tooBig
            ? "Selected \(label). It does not fit in app storage, so it opens read-only from its own file, without a copy."
            : "Selected \(label). It opens read-only from its own file, without a copy."
    }

    static func mounted(tooBig: Bool) -> String {
        tooBig
            ? "Read-only: this container does not fit in app storage, so it is read from its own file without a copy."
            : "Read-only, read from its own file without a copy."
    }
}
