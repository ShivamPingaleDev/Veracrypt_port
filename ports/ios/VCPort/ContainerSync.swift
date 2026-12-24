import CryptoKit
import Darwin
import Foundation

/// Security-scoped grants this session holds. Each hold is paired with one
/// release, and session reset and Panic release everything (issue #61).
final class ScopedGrants {
    static let shared = ScopedGrants()
    private var held: [URL: Int] = [:]
    private let lock = NSLock()

    /// Starts access and records it. False when the URL needs no grant
    /// (app-owned files) or the system refused one.
    @discardableResult
    func hold(_ url: URL) -> Bool {
        guard url.startAccessingSecurityScopedResource() else { return false }
        lock.lock()
        held[url, default: 0] += 1
        lock.unlock()
        return true
    }

    func release(_ url: URL) {
        lock.lock()
        guard let n = held[url], n > 0 else {
            lock.unlock()
            return
        }
        held[url] = n == 1 ? nil : n - 1
        lock.unlock()
        url.stopAccessingSecurityScopedResource()
    }

    /// Release every grant except those of files a mounted slot still saves to.
    func releaseAll(keeping: [URL] = []) {
        lock.lock()
        var all = held
        held = [:]
        for url in keeping {
            if let n = all.removeValue(forKey: url) { held[url] = n }
        }
        lock.unlock()
        for (url, n) in all {
            for _ in 0..<n { url.stopAccessingSecurityScopedResource() }
        }
    }

    var count: Int {
        lock.lock()
        defer { lock.unlock() }
        return held.values.reduce(0, +)
    }
}

/// Size and modification time of the file on the drive. A save refuses to
/// write when this no longer matches what the app copied or last saved.
struct SourceStamp: Equatable {
    let size: Int64
    let modified: Date?
}

/// What the drive held after the last copy-in or save: one SHA-256 per chunk.
struct ContainerBaseline {
    let chunkSize: Int
    let digests: [Data]
    let stamp: SourceStamp
}

/// A container picked in Files: a USB drive (FAT, exFAT, APFS), iCloud
/// Drive or On My iPhone. The volume is mounted from an app-cache copy; this
/// keeps the picked file separate from that copy for the life of the mount,
/// so dismount and auto-save write back to the drive (issue #11).
final class PickedContainer {
    private(set) var source: URL
    let name: String
    /// In memory only, never written to disk: the app keeps no record of
    /// which files were opened. It finds the file again after the drive is
    /// unplugged and plugged back in during the session.
    private var bookmark: Data?
    private var holdsGrant: Bool
    private let stateLock = NSLock()
    fileprivate let saveLock = NSLock()
    private var _baseline: ContainerBaseline?
    private var _lastOutcome: ContainerSync.Outcome?
    private var _cacheURL: URL?

    init(source: URL) {
        self.source = source
        name = source.lastPathComponent
        holdsGrant = ScopedGrants.shared.hold(source)
        bookmark = try? source.bookmarkData(options: [], includingResourceValuesForKeys: nil, relativeTo: nil)
    }

    var baseline: ContainerBaseline? {
        get {
            stateLock.lock()
            defer { stateLock.unlock() }
            return _baseline
        }
        set {
            stateLock.lock()
            _baseline = newValue
            stateLock.unlock()
        }
    }

    /// The app copy this pick was last copied into. A pick only applies to
    /// containerURL when containerURL is this copy.
    var cacheURL: URL? {
        get {
            stateLock.lock()
            defer { stateLock.unlock() }
            return _cacheURL
        }
        set {
            stateLock.lock()
            _cacheURL = newValue
            stateLock.unlock()
        }
    }

    /// How the last save ended, for the lock and Home status lines.
    var lastOutcome: ContainerSync.Outcome? {
        get {
            stateLock.lock()
            defer { stateLock.unlock() }
            return _lastOutcome
        }
        set {
            stateLock.lock()
            _lastOutcome = newValue
            stateLock.unlock()
        }
    }

    /// Give back the grant and drop the bookmark. Safe to call twice.
    func forget() {
        stateLock.lock()
        let release = holdsGrant
        holdsGrant = false
        bookmark = nil
        _baseline = nil
        let url = source
        stateLock.unlock()
        if release { ScopedGrants.shared.release(url) }
    }

    /// The picked file when it is reachable now, else nil (drive unplugged,
    /// file renamed or deleted elsewhere).
    func reachableSource() -> URL? {
        stateLock.lock()
        let current = source
        let mark = bookmark
        stateLock.unlock()
        if FileManager.default.fileExists(atPath: current.path) { return current }
        guard let mark else { return nil }
        var stale = false
        guard let found = try? URL(resolvingBookmarkData: mark, options: [], relativeTo: nil, bookmarkDataIsStale: &stale) else {
            return nil
        }
        let granted = ScopedGrants.shared.hold(found)
        guard FileManager.default.fileExists(atPath: found.path) else {
            if granted { ScopedGrants.shared.release(found) }
            return nil
        }
        stateLock.lock()
        let old = source
        let oldGrant = holdsGrant
        source = found
        holdsGrant = granted
        if stale {
            bookmark = try? found.bookmarkData(options: [], includingResourceValuesForKeys: nil, relativeTo: nil)
        }
        stateLock.unlock()
        if oldGrant { ScopedGrants.shared.release(old) }
        return found
    }
}

/// Copy a picked container into app storage and save it back. Saves never
/// truncate the file on the drive first. Containers up to `atomicLimit` are
/// written in full next to the original and swapped in. Bigger containers,
/// and drives where the picker grants only the one file (no sibling may be
/// created), get only the changed chunks written in place, data first and
/// the header areas last, then flushed to the device and read back.
enum ContainerSync {
    static let chunkSize = 1 << 20
    /// A var only so tests can force the in-place path.
    static var atomicLimit: Int64 = 512 << 20
    /// VeraCrypt keeps the primary and hidden headers in the first 128 KiB
    /// and their backups in the last 128 KiB.
    static let headerArea: Int64 = 128 * 1024

    enum CopyInError: Error, Equatable {
        case notReachable
        case changedWhileCopying
        case readFailed
        case cancelled

        var message: String {
            switch self {
            case .notReachable:
                return "The container is not reachable. If it is on a USB drive, plug the drive in and pick the file again."
            case .changedWhileCopying:
                return "The container changed while it was being copied. Pick it again from Files."
            case .readFailed:
                return AppStorageSpace.unreadable
            case .cancelled:
                return "Copy cancelled."
            }
        }
    }

    enum Outcome: Equatable {
        /// Nothing changed since the last save; the drive was not written.
        case unchanged
        /// A verified full copy replaced the original.
        case replaced
        /// This many changed chunks were written in place and read back.
        case patched(Int)
        /// The drive or the file is not there. Nothing was written.
        case driveMissing
        /// The file on the drive changed since it was copied in. Not overwritten.
        case changedElsewhere
        /// Nothing was written; the original is unchanged.
        case failed
        /// A write in place stopped part-way. Data chunks may be new and the
        /// headers old; the volume still opens with the old password.
        case partlyWritten
        /// Written, but the drive did not read back the same bytes. Do not
        /// trust the file on the drive until a save succeeds.
        case verifyFailed

        var saved: Bool {
            switch self {
            case .unchanged, .replaced, .patched: return true
            default: return false
            }
        }
    }

    static func digest(_ data: Data) -> Data {
        Data(SHA256.hash(data: data))
    }

    static func stamp(_ url: URL) -> SourceStamp? {
        var fresh = url
        fresh.removeAllCachedResourceValues()
        guard let values = try? fresh.resourceValues(forKeys: [.fileSizeKey, .contentModificationDateKey]),
              let size = values.fileSize else { return nil }
        return SourceStamp(size: Int64(size), modified: values.contentModificationDate)
    }

    /// Push file data to the device, not only the drive's cache. False means
    /// the data may not be stored, and the save must not be called done.
    static func syncToDevice(_ handle: FileHandle) -> Bool {
        deviceFlush(handle.fileDescriptor)
    }

    /// A var only so tests can make a flush fail.
    static var deviceFlush: (Int32) -> Bool = flushDescriptor

    /// fsync stands in only where the file system has no F_FULLFSYNC. After a
    /// real IO error it is not asked: the kernel reports a lost write once,
    /// so a second flush can succeed with the data gone.
    static func flushDescriptor(_ fd: Int32) -> Bool {
        while fcntl(fd, F_FULLFSYNC) == -1 {
            switch errno {
            case EINTR: continue
            case ENOTSUP, EOPNOTSUPP, ENOTTY, EINVAL: return fsync(fd) == 0
            default: return false
            }
        }
        return true
    }

    // MARK: Copy in

    /// Chunked copy with progress, so a multi-GB file on a USB drive neither
    /// freezes the screen nor finishes unnoticed. Records a digest per chunk.
    static func copyIn(
        _ picked: PickedContainer,
        to dest: URL,
        progress: (Int) -> Void = { _ in },
        cancelled: () -> Bool = { false }
    ) -> Result<Void, CopyInError> {
        guard let source = picked.reachableSource() else { return .failure(.notReachable) }
        var result: Result<Void, CopyInError> = .failure(.readFailed)
        var coordError: NSError?
        NSFileCoordinator(filePresenter: nil).coordinate(readingItemAt: source, options: [.withoutChanges], error: &coordError) { url in
            guard let before = stamp(url) else {
                result = .failure(.notReachable)
                return
            }
            guard let input = try? FileHandle(forReadingFrom: url) else {
                result = .failure(.readFailed)
                return
            }
            bypassCache(input)
            defer { try? input.close() }
            try? FileManager.default.removeItem(at: dest)
            guard FileManager.default.createFile(atPath: dest.path, contents: nil),
                  let output = try? FileHandle(forWritingTo: dest) else {
                result = .failure(.readFailed)
                return
            }
            bypassCache(output)
            defer { try? output.close() }
            var digests: [Data] = []
            var copied: Int64 = 0
            let total = max(before.size, 1)
            var lastPct = -1
            while true {
                if cancelled() {
                    result = .failure(.cancelled)
                    return
                }
                let chunk: Data
                do {
                    chunk = try autoreleasepool { try input.read(upToCount: chunkSize) ?? Data() }
                } catch {
                    result = .failure(.readFailed)
                    return
                }
                if chunk.isEmpty { break }
                do {
                    try output.write(contentsOf: chunk)
                } catch {
                    result = .failure(.readFailed)
                    return
                }
                digests.append(digest(chunk))
                copied += Int64(chunk.count)
                let pct = Int(min(99, copied * 100 / total))
                if pct != lastPct {
                    lastPct = pct
                    progress(pct)
                }
            }
            guard let after = stamp(url), after == before, copied == before.size else {
                result = .failure(.changedWhileCopying)
                return
            }
            // Check the app copy from storage, not from memory, before use.
            guard syncToDevice(output), deviceDigests(dest) == digests else {
                result = .failure(.readFailed)
                return
            }
            picked.baseline = ContainerBaseline(chunkSize: chunkSize, digests: digests, stamp: after)
            result = .success(())
        }
        if coordError != nil, case .failure(.readFailed) = result {
            return .failure(picked.reachableSource() == nil ? .notReachable : .readFailed)
        }
        if case .failure = result { try? FileManager.default.removeItem(at: dest) }
        return result
    }

    // MARK: Save back

    static func cacheDigests(_ cache: URL, progress: (Int) -> Void) -> (digests: [Data], size: Int64)? {
        guard let input = try? FileHandle(forReadingFrom: cache) else { return nil }
        defer { try? input.close() }
        let total = max(Int64(AppStorageSpace.fileSize(cache)), 1)
        var digests: [Data] = []
        var size: Int64 = 0
        while true {
            guard let chunk = try? autoreleasepool(invoking: { try input.read(upToCount: chunkSize) ?? Data() }) else {
                return nil
            }
            if chunk.isEmpty { break }
            digests.append(digest(chunk))
            size += Int64(chunk.count)
            progress(Int(min(99, size * 100 / total)))
        }
        return (digests, size)
    }

    /// Chunks that differ from the baseline. Header chunks go last so a write
    /// that stops part-way leaves the old headers, which still open the volume.
    static func changedChunks(current: [Data], baseline: [Data], size: Int64, chunkSize: Int = ContainerSync.chunkSize) -> [Int] {
        let changed = current.indices.filter { $0 >= baseline.count || current[$0] != baseline[$0] }
        let isHeader: (Int) -> Bool = { isHeaderChunk($0, size: size, chunkSize: chunkSize) }
        return changed.filter { !isHeader($0) } + changed.filter(isHeader)
    }

    static func isHeaderChunk(_ i: Int, size: Int64, chunkSize: Int = ContainerSync.chunkSize) -> Bool {
        let start = Int64(i) * Int64(chunkSize)
        let end = start + Int64(chunkSize)
        return start < headerArea || end > size - headerArea
    }

    static func save(cache: URL, to picked: PickedContainer, progress: (Int) -> Void = { _ in }) -> Outcome {
        picked.saveLock.lock()
        defer { picked.saveLock.unlock() }
        let outcome = saveLocked(cache: cache, picked: picked, progress: progress)
        picked.lastOutcome = outcome
        return outcome
    }

    private static func saveLocked(cache: URL, picked: PickedContainer, progress: (Int) -> Void) -> Outcome {
        guard let base = picked.baseline else { return .failed }
        guard let source = picked.reachableSource(), let now = stamp(source) else { return .driveMissing }
        if now != base.stamp { return .changedElsewhere }
        guard let current = cacheDigests(cache, progress: { progress($0 / 4) }) else { return .failed }
        let changed = changedChunks(current: current.digests, baseline: base.digests, size: current.size)
        if changed.isEmpty && current.size == base.stamp.size { return .unchanged }

        var outcome: Outcome = .failed
        let sameSize = current.size == base.stamp.size
        var triedWhole = false
        if current.size <= atomicLimit || !sameSize {
            triedWhole = true
            outcome = replaceWhole(cache: cache, source: source, expected: current.size, digests: current.digests)
        }
        // Fall back to the in-place write only when the whole-file attempt
        // left the original untouched (.failed), never after a swap.
        if sameSize && (!triedWhole || outcome == .failed) {
            if picked.reachableSource() == nil { return .driveMissing }
            outcome = patchInPlace(
                cache: cache,
                source: source,
                chunks: changed,
                digests: current.digests,
                before: base.digests
            ) {
                progress(25 + $0 * 3 / 4)
            }
        }
        if outcome.saved, let after = stamp(source) {
            picked.baseline = ContainerBaseline(chunkSize: chunkSize, digests: current.digests, stamp: after)
        } else if outcome == .partlyWritten || outcome == .verifyFailed {
            // Some chunks are new now. Keep the old stamp check from blocking
            // Save again: take the drive's current state as the new stamp, and
            // mark every chunk changed so the next save rewrites them all.
            if let after = stamp(source) {
                picked.baseline = ContainerBaseline(chunkSize: chunkSize, digests: [], stamp: after)
            }
        } else if picked.reachableSource() == nil {
            return .driveMissing
        }
        return outcome
    }

    /// Keep this handle's reads and writes out of the page cache. Writers
    /// need it as much as readers: F_NOCACHE does not drop pages that are
    /// already cached, so a read-back after a cached write can be answered
    /// from memory instead of from the drive.
    static func bypassCache(_ handle: FileHandle) {
        _ = fcntl(handle.fileDescriptor, F_NOCACHE, 1)
    }

    /// Open for reading past the page cache, so a check sees what the
    /// device holds and not what the app just wrote into memory.
    static func uncachedReader(_ url: URL) -> FileHandle? {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return nil }
        bypassCache(handle)
        return handle
    }

    /// Copy past the page cache and flush. False when any step failed; the
    /// caller removes what was written.
    static func copyToDevice(from: URL, to: URL) -> Bool {
        guard let input = try? FileHandle(forReadingFrom: from) else { return false }
        defer { try? input.close() }
        guard FileManager.default.createFile(atPath: to.path, contents: nil),
              let output = try? FileHandle(forWritingTo: to) else { return false }
        defer { try? output.close() }
        bypassCache(output)
        do {
            while true {
                let chunk = try autoreleasepool { try input.read(upToCount: chunkSize) ?? Data() }
                if chunk.isEmpty { break }
                try output.write(contentsOf: chunk)
            }
        } catch {
            return false
        }
        return syncToDevice(output)
    }

    /// Flush a file that is already in place, such as one just swapped in.
    static func flushFile(_ url: URL) -> Bool {
        guard let handle = try? FileHandle(forUpdating: url) else { return false }
        defer { try? handle.close() }
        return syncToDevice(handle)
    }

    /// SHA-256 of each listed chunk, read from the device.
    static func deviceDigests(_ url: URL, chunks: [Int]) -> [Data]? {
        guard let handle = uncachedReader(url) else { return nil }
        defer { try? handle.close() }
        var out: [Data] = []
        for i in chunks {
            guard (try? handle.seek(toOffset: UInt64(i) * UInt64(chunkSize))) != nil,
                  let data = try? autoreleasepool(invoking: { try handle.read(upToCount: chunkSize) ?? Data() }) else {
                return nil
            }
            out.append(digest(data))
        }
        return out
    }

    /// SHA-256 of every chunk of a file, read from the device.
    static func deviceDigests(_ url: URL) -> [Data]? {
        guard let handle = uncachedReader(url) else { return nil }
        defer { try? handle.close() }
        var out: [Data] = []
        while true {
            guard let data = try? autoreleasepool(invoking: { try handle.read(upToCount: chunkSize) ?? Data() }) else {
                return nil
            }
            if data.isEmpty { break }
            out.append(digest(data))
        }
        return out
    }

    /// Full copy beside the original, flushed, read back and checked chunk by
    /// chunk, then swapped in, then flushed and read back once more. The
    /// original is untouched until the swap; any mismatch before it fails
    /// closed with the original intact.
    static func replaceWhole(cache: URL, source: URL, expected: Int64, digests: [Data]) -> Outcome {
        var outcome: Outcome = .failed
        var coordError: NSError?
        NSFileCoordinator(filePresenter: nil).coordinate(writingItemAt: source, options: [.forReplacing], error: &coordError) { url in
            let fm = FileManager.default
            let staging = url.deletingLastPathComponent()
                .appendingPathComponent(url.lastPathComponent + ".vcport-new")
            do {
                if fm.fileExists(atPath: staging.path) {
                    try fm.removeItem(at: staging)
                }
                guard copyToDevice(from: cache, to: staging) else {
                    try? fm.removeItem(at: staging)
                    return
                }
                let staged = Int64(AppStorageSpace.fileSize(staging))
                if expected <= 0 || staged != expected {
                    try? fm.removeItem(at: staging)
                    return
                }
                guard deviceDigests(staging) == digests else {
                    try? fm.removeItem(at: staging)
                    return
                }
                if fm.fileExists(atPath: url.path) {
                    _ = try fm.replaceItemAt(url, withItemAt: staging)
                } else {
                    try fm.moveItem(at: staging, to: url)
                }
                outcome = flushFile(url) && deviceDigests(url) == digests ? .replaced : .verifyFailed
            } catch {
                try? fm.removeItem(at: staging)
            }
        }
        return outcome
    }

    /// Write only the changed chunks into the original. Before any write,
    /// the drive's copy of each of those chunks must still match what was
    /// copied in, or nothing is written. Data first, headers last, flushed,
    /// then every written chunk is read back from the device and checked.
    static func patchInPlace(
        cache: URL,
        source: URL,
        chunks: [Int],
        digests: [Data],
        before: [Data],
        progress: (Int) -> Void
    ) -> Outcome {
        var outcome: Outcome = .failed
        var coordError: NSError?
        NSFileCoordinator(filePresenter: nil).coordinate(writingItemAt: source, options: [.forMerging], error: &coordError) { url in
            let known = chunks.filter { $0 < before.count }
            if !known.isEmpty {
                guard let onDrive = deviceDigests(url, chunks: known) else { return }
                if onDrive != known.map({ before[$0] }) {
                    outcome = .changedElsewhere
                    return
                }
            }
            guard let input = try? FileHandle(forReadingFrom: cache),
                  let output = try? FileHandle(forUpdating: url) else { return }
            defer {
                try? input.close()
                try? output.close()
            }
            bypassCache(output)
            // A drive that cannot flush is not written to at all.
            guard syncToDevice(output) else { return }
            var wrote = 0
            var headersStarted = false
            let size = Int64(AppStorageSpace.fileSize(cache))
            let firstHeader = chunks.firstIndex { isHeaderChunk($0, size: size) } ?? chunks.count
            do {
                for (n, i) in chunks.enumerated() {
                    if n == firstHeader && !headersStarted {
                        // Data is on the device before any header changes.
                        headersStarted = true
                        guard syncToDevice(output) else {
                            outcome = wrote == 0 ? .failed : .partlyWritten
                            return
                        }
                    }
                    let offset = UInt64(i) * UInt64(chunkSize)
                    try input.seek(toOffset: offset)
                    let chunk = try autoreleasepool { try input.read(upToCount: chunkSize) ?? Data() }
                    guard digest(chunk) == digests[i] else {
                        // The app copy changed under the save. Stop.
                        outcome = wrote == 0 ? .failed : .partlyWritten
                        return
                    }
                    try output.seek(toOffset: offset)
                    try output.write(contentsOf: chunk)
                    wrote += 1
                    progress((n + 1) * 90 / max(chunks.count, 1))
                }
            } catch {
                outcome = wrote == 0 ? .failed : .partlyWritten
                return
            }
            guard syncToDevice(output), let back = deviceDigests(url, chunks: chunks) else {
                outcome = .verifyFailed
                return
            }
            outcome = back == chunks.map({ digests[$0] }) ? .patched(chunks.count) : .verifyFailed
        }
        return outcome
    }
}
