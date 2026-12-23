import Foundation
import SwiftUI

/// Panic-path file cleanup. Each file is opened, unlinked, and only then
/// overwritten with zeros through the open handle on a background queue, so
/// the name is gone before panic returns and the UI never waits on disk I/O.
/// If the app is killed mid-way the files are already unlinked.
enum PanicShred {
    /// Largest file overwritten in the caller's thread. A bigger one is
    /// unlinked first and overwritten through its open handle on the shred
    /// queue (#29: it used to be only unlinked, leaving plaintext).
    static let overwriteCap = 64 * 1024 * 1024
    static let chunk = 1 << 20
    /// At most this many unlinked files stay open for a background overwrite.
    static let maxPending = 512

    private static let queue = DispatchQueue(label: "dev.shivampingale.vcport.shred", qos: .utility)

    /// Unlink everything under `url` (or `url` itself). `overwrite` false is for
    /// ciphertext container copies, which only need unlinking.
    static func shred(_ url: URL, overwrite: Bool, budget: inout Int) {
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: url.path, isDirectory: &isDir) else { return }
        if isDir.boolValue {
            if let children = try? fm.contentsOfDirectory(at: url, includingPropertiesForKeys: nil) {
                for child in children { shred(child, overwrite: overwrite, budget: &budget) }
            }
            try? fm.removeItem(at: url)
            return
        }
        let length = (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0
        var handle: FileHandle?
        if overwrite && length > 0 && budget > 0 {
            handle = try? FileHandle(forWritingTo: url)
        }
        try? fm.removeItem(at: url)
        guard let open = handle else { return }
        budget -= 1
        queue.async {
            let zeros = Data(count: chunk)
            var left = length
            try? open.seek(toOffset: 0)
            while left > 0 {
                let n = min(left, chunk)
                try? open.write(contentsOf: n == chunk ? zeros : zeros.prefix(n))
                left -= n
            }
            try? open.synchronize()
            try? open.close()
        }
    }

    static func shredOne(_ url: URL) {
        var budget = 1
        shred(url, overwrite: true, budget: &budget)
    }

    /// Everything in the app's temporary and caches folders. Container copies
    /// live there too; they are ciphertext but still go, as Android does.
    static func sweepLeftovers() {
        var budget = maxPending
        let fm = FileManager.default
        var roots = [fm.temporaryDirectory]
        if let caches = fm.urls(for: .cachesDirectory, in: .userDomainMask).first {
            roots.append(caches)
        }
        for root in roots {
            guard let items = try? fm.contentsOfDirectory(at: root, includingPropertiesForKeys: nil) else { continue }
            for item in items { shred(item, overwrite: true, budget: &budget) }
        }
    }
}

/// Synchronous overwrite-then-delete for plaintext temp files (share copies,
/// preview copies). Same rules as Android PlainWipe (#62): the overwrite
/// uses a fixed 1 MiB buffer, never a buffer the size of the file, and the
/// file is removed even when the overwrite fails.
enum PlainWipe {
    static func wipe(_ url: URL, overwriteCap: Int = PanicShred.overwriteCap) {
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: url.path, isDirectory: &isDir) else { return }
        defer { try? fm.removeItem(at: url) }
        if isDir.boolValue {
            if let children = try? fm.contentsOfDirectory(at: url, includingPropertiesForKeys: nil) {
                children.forEach { wipe($0, overwriteCap: overwriteCap) }
            }
            return
        }
        let length = (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0
        if length > overwriteCap {
            // Too big to zero here: unlink now, overwrite in the background.
            PanicShred.shredOne(url)
            return
        }
        guard length > 0, let handle = try? FileHandle(forWritingTo: url) else { return }
        defer { try? handle.close() }
        let chunk = PanicShred.chunk
        let zeros = Data(count: chunk)
        var left = length
        do {
            try handle.seek(toOffset: 0)
            while left > 0 {
                let n = min(left, chunk)
                try handle.write(contentsOf: n == chunk ? zeros : zeros.prefix(n))
                left -= n
            }
            try handle.synchronize()
        } catch {
            // Fall through: the deferred remove still runs.
        }
    }
}

/// Plain cover shown while the scene is not active, so the app-switcher
/// snapshot iOS writes to disk shows no file names or passwords.

struct PrivacyCover: View {
    var body: some View {
        ZStack {
            Color(red: 10 / 255, green: 108 / 255, blue: 206 / 255)
                .ignoresSafeArea()
            VStack(spacing: 12) {
                Image(systemName: "lock.fill")
                    .font(.system(size: 44))
                Text("VC Port")
                    .font(.title2.weight(.semibold))
            }
            .foregroundStyle(.white)
        }
        .accessibilityHidden(true)
    }
}
