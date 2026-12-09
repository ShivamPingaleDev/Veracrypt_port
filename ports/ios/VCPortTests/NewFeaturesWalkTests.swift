import Foundation
import XCTest
@testable import VCPort

/// UI-session walk for the Dec 2026 fixes, through ContentView's state:
///  - Panic wipe closes the volume, clears typed secrets, drops picked
///    keyfiles and the selected container (PR #89, issue #66).
///  - Emoji password typed into the Open form, long and emoji file names,
///    on FAT and exFAT (PR #87).
///  - Nested folder rename/delete leaves the root alone (PR #90).
///  - Idle close during a large copy: volume closes, nothing partial left,
///    volume still opens (PR #88).
///  - Home / app switcher wipes decrypted share copies (#40), and a closed
///    handle never reaches a volume opened after it (#13).
final class NewFeaturesWalkTests: XCTestCase {
    private let fm = FileManager.default

    private func work(_ name: String) -> URL {
        let docs = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let dir = docs.appendingPathComponent("ui-new-\(name)", isDirectory: true)
        try? fm.removeItem(at: dir)
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    private func makeVolume(_ dir: URL, _ name: String, _ pw: String, fs: String, mib: UInt64 = 8) -> URL {
        let t = VcPortTesting.shared
        VcMobileBridge.resetEntropy()
        onMain { t.fillEntropy() }
        let vol = dir.appendingPathComponent(name)
        XCTAssertEqual(
            0,
            VcMobileBridge.createVolume(
                path: vol.path, password: pw, pim: 1, sizeBytes: mib << 20,
                cipher: "AES", kdf: "HMAC-SHA-512", keyfiles: [], filesystem: fs
            ),
            "create \(fs) volume"
        )
        return vol
    }

    private func openThroughUi(_ vol: URL, _ pw: String) {
        let t = VcPortTesting.shared
        onMain { t.selectTab(0) }
        onMain { t.selectContainer(vol) }
        onMain { t.setVolumePassword(pw) }
        onMain { t.setVolumePim("1") }
        onMain { t.openVolume() }
        waitUntil(120) { onMainValue { t.volumeOpen() && !t.busy() } }
    }

    private func start() {
        continueAfterFailure = false
        waitReady()
        let t = VcPortTesting.shared
        t.skipSystemPickers = true
        onMain { t.lockSession() }
        waitUntil(30) { !onMainValue { t.volumeOpen() || t.busy() } }
    }

    func testPanicWipeClosesVolumeAndClearsKeyfiles() {
        start()
        let t = VcPortTesting.shared
        let dir = work("panic")
        let pw = "panic-walk-ok"
        let vol = makeVolume(dir, "panic.hc", pw, fs: "FAT")
        openThroughUi(vol, pw)
        XCTAssertTrue(onMainValue { t.volumeOpen() })

        // Pick a keyfile after opening: panic must drop it (issue #66).
        let key = dir.appendingPathComponent("picked.key")
        try? Data(repeating: 0x5A, count: 64).write(to: key)
        onMain { t.addKeyfiles([key]) }
        onMain { t.setVolumePassword("typed-but-not-used") }
        XCTAssertFalse(onMainValue { t.keyfileURLs() }.isEmpty)

        // A leftover in tmp must be gone after panic.
        let leftover = fm.temporaryDirectory.appendingPathComponent("panic-leftover.txt")
        try? Data("leftover".utf8).write(to: leftover)

        onMain { t.panicWipe() }
        waitUntil(15) { onMainValue { t.status() }.contains("Panic wipe complete. Volumes closed") }
        XCTAssertFalse(onMainValue { t.volumeOpen() }, "panic closes the volume")
        XCTAssertTrue(onMainValue { t.keyfileURLs() }.isEmpty, "panic drops picked keyfiles")
        XCTAssertEqual(onMainValue { t.containerName() }, "", "panic forgets the selected container")
        XCTAssertEqual(onMainValue { t.volumePassword() }, "")
        XCTAssertEqual(onMainValue { t.volumePim() }, "0")
        XCTAssertTrue(onMainValue { t.entryNames() }.isEmpty)
        XCTAssertFalse(fm.fileExists(atPath: leftover.path), "panic unlinks tmp leftovers")
        XCTAssertEqual(0, VcMobileBridge.closeAll(), "closing again after panic is harmless")

        // The container itself survives and still opens.
        var err: Int32 = 0
        let h = VcMobileBridge.open(path: vol.path, password: pw, pim: 1, keyfiles: [], error: &err)
        XCTAssertNotNil(h, "volume opens after panic: \(err)")
        if let h { VcMobileBridge.close(h) }
    }

    func testEmojiPasswordLongNamesNestedFoldersFat() {
        emojiPasswordLongNamesNestedFolders(fs: "FAT")
    }

    func testEmojiPasswordLongNamesNestedFoldersExfat() {
        emojiPasswordLongNamesNestedFolders(fs: "exFAT")
    }

    private func emojiPasswordLongNamesNestedFolders(fs: String) {
        start()
        let t = VcPortTesting.shared
        let dir = work("names-\(fs)")
        let pw = "🔐 vc-port ключ 🦊 密码"
        let vol = makeVolume(dir, "names-\(fs).hc", pw, fs: fs, mib: 16)
        openThroughUi(vol, pw)
        XCTAssertEqual(onMainValue { t.volumePassword() }, "", "password field clears after open")

        let longName = String(repeating: "L", count: 120) + "-long-name-" + String(repeating: "x", count: 80) + ".txt"
        let emojiName = "📷 holiday 🌴 Ünïcödé.jpg"
        let src = dir.appendingPathComponent("src", isDirectory: true)
        try? fm.createDirectory(at: src, withIntermediateDirectories: true)
        let longURL = src.appendingPathComponent(longName)
        let emojiURL = src.appendingPathComponent(emojiName)
        let longBytes = Data("long-name-ok\n".utf8)
        let emojiBytes = Data((0..<70_000).map { UInt8($0 % 251) })
        XCTAssertNoThrow(try longBytes.write(to: longURL))
        XCTAssertNoThrow(try emojiBytes.write(to: emojiURL))

        onMain { t.selectTab(2) }
        onMain { t.importFiles([longURL, emojiURL]) }
        waitUntil(60) {
            let names = onMainValue { t.entryNames() }
            return names.contains(longName) && names.contains(emojiName) && !onMainValue { t.busy() }
        }
        let outLong = dir.appendingPathComponent("out-long.txt")
        let outEmoji = dir.appendingPathComponent("out-emoji.jpg")
        // Swift == compares canonically, but the volume compares bytes. iOS can
        // hand the file name back decomposed (NFD), so export by the exact
        // name the listing shows, as the app's own UI does, and record the form.
        let listed = onMainValue { t.entryNames() }.first { $0 == emojiName } ?? emojiName
        let nfdOnDisk = listed.unicodeScalars.count != emojiName.unicodeScalars.count
        print("emoji name listed as \(listed.unicodeScalars.map { String($0.value, radix: 16) }.joined(separator: " ")) (decomposed: \(nfdOnDisk))")
        XCTAssertFalse(nfdOnDisk, "new names are stored precomposed (NFC), as Windows and Android write them")
        XCTAssertTrue(onMainValue { t.exportNamed(longName, outLong) })
        XCTAssertTrue(onMainValue { t.exportNamed(listed, outEmoji) }, "export by listed emoji name (decomposed: \(nfdOnDisk))")
        XCTAssertEqual(try? Data(contentsOf: outLong), longBytes)
        XCTAssertEqual(try? Data(contentsOf: outEmoji), emojiBytes)

        // Nested folders on a second handle to the same file is unsafe, so
        // dismount first and work on the closed container.
        onMain { t.lockSession() }
        waitUntil(60) { !onMainValue { t.volumeOpen() || t.busy() } }
        var err: Int32 = 0
        guard let h = VcMobileBridge.open(path: vol.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
            XCTFail("emoji password reopens after dismount: \(err)")
            return
        }
        let note = src.appendingPathComponent("NOTE.TXT")
        try? Data("nested-ok\n".utf8).write(to: note)
        XCTAssertEqual(0, VcMobileBridge.mkdir(h, parent: "/", name: "Docs"))
        XCTAssertEqual(0, VcMobileBridge.mkdir(h, parent: "/Docs", name: "Inner"))
        XCTAssertEqual(0, VcMobileBridge.importFile(h, destDir: "/Docs", src: note.path, destName: "NOTE.TXT"))
        XCTAssertEqual(0, VcMobileBridge.importFile(h, destDir: "/Docs/Inner", src: note.path, destName: "deep 🌊.txt"))
        XCTAssertEqual(0, VcMobileBridge.renameFile(h, path: "/Docs/NOTE.TXT", newName: "Renamed note.txt"))
        XCTAssertEqual(0, VcMobileBridge.deleteFile(h, path: "/Docs/Inner/deep 🌊.txt"))
        XCTAssertEqual(0, VcMobileBridge.rmdir(h, path: "/Docs/Inner"))
        let docs = ((try? VcMobileBridge.listDir(h, path: "/Docs").get()) ?? []).map(\.name)
        XCTAssertTrue(docs.contains("Renamed note.txt"), "rename landed in /Docs: \(docs)")
        XCTAssertFalse(docs.contains("Inner"), "Inner removed: \(docs)")
        let root = VcMobileBridge.listRoot(h).map(\.name)
        XCTAssertTrue(root.contains(longName), "root keeps the long name")
        XCTAssertTrue(root.contains(emojiName), "root keeps the emoji name")
        XCTAssertTrue(root.contains("Docs"))
        VcMobileBridge.close(h)
    }

    /// #40: share a decrypted file, leave the app: the temp copy is gone.
    func testHomeLeaveWipesDecryptedShareCopies() {
        start()
        let t = VcPortTesting.shared
        let dir = work("share-leave")
        let pw = "share-leave-ok"
        let vol = makeVolume(dir, "share.hc", pw, fs: "FAT")
        openThroughUi(vol, pw)
        let note = dir.appendingPathComponent("SHARE.TXT")
        try? Data("decrypted-share-copy\n".utf8).write(to: note)
        onMain { t.selectTab(2) }
        onMain { t.importFiles([note]) }
        waitUntil(30) { onMainValue { t.entryNames().contains("SHARE.TXT") && !t.busy() } }
        onMain { t.selectNames(["SHARE.TXT"]) }
        onMain { t.shareSelected() }
        waitUntil(30) { onMainValue { !t.lastPlainPaths().isEmpty && !t.busy() } }
        let copies = onMainValue { t.lastPlainPaths() }
        XCTAssertFalse(copies.isEmpty)
        for url in copies {
            XCTAssertTrue(fm.fileExists(atPath: url.path), "share copy written: \(url.lastPathComponent)")
        }
        onMain { t.homeLeave() }
        pump(1.0)
        XCTAssertFalse(onMainValue { t.volumeOpen() }, "leave closes the volume")
        for url in copies {
            XCTAssertFalse(fm.fileExists(atPath: url.path), "leave wiped \(url.lastPathComponent)")
        }
        XCTAssertTrue(onMainValue { t.lastPlainPaths() }.isEmpty)
    }

    /// #13: a closed handle is refused, even after new volumes open.
    func testClosedHandleNeverReachesANewVolume() {
        start()
        let dir = work("stale-handle")
        let pw = "stale-handle-ok"
        let a = makeVolume(dir, "a.hc", pw, fs: "FAT")
        let b = makeVolume(dir, "b.hc", pw, fs: "exFAT")
        var err: Int32 = 0
        guard let stale = VcMobileBridge.open(path: a.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
            XCTFail("open A: \(err)")
            return
        }
        VcMobileBridge.close(stale)
        var seen: Set<UInt> = [UInt(bitPattern: Int(bitPattern: UnsafeRawPointer(stale)))]
        var live: OpaquePointer?
        for i in 0..<6 {
            live = VcMobileBridge.open(path: (i % 2 == 0 ? b : a).path, password: pw, pim: 1, keyfiles: [], error: &err)
            guard let h = live else {
                XCTFail("reopen \(i): \(err)")
                return
            }
            let bits = UInt(bitPattern: Int(bitPattern: UnsafeRawPointer(h)))
            XCTAssertTrue(seen.insert(bits).inserted, "handle values are never reused")
            XCTAssertEqual(bits & 1, 1, "handles are opaque tokens, not addresses")
            if i < 5 { VcMobileBridge.close(h) }
        }
        XCTAssertNotEqual(VcMobileBridge.mkdir(stale, parent: "/", name: "STALE"), 0, "stale handle refused")
        if let h = live {
            XCTAssertFalse(VcMobileBridge.listRoot(h).contains { $0.name == "STALE" }, "new volume untouched")
            VcMobileBridge.close(h)
        }
    }

    func testIdleCloseDuringLargeCopy() {
        start()
        let t = VcPortTesting.shared
        let dir = work("copy-close")
        let pw = "copy-close-ok"
        let vol = makeVolume(dir, "copy.hc", pw, fs: "FAT", mib: 96)
        openThroughUi(vol, pw)
        let big = dir.appendingPathComponent("BIG.BIN")
        let chunk = Data((0..<(1 << 20)).map { UInt8($0 % 253) })
        fm.createFile(atPath: big.path, contents: nil)
        let out = try! FileHandle(forWritingTo: big)
        for _ in 0..<64 { out.write(chunk) }
        try? out.close()

        onMain { t.selectTab(2) }
        onMain { t.importFiles([big]) }
        waitUntil(10) { onMainValue { t.busy() } }
        pump(0.3)
        onMain { t.fireIdleTimeout() }
        waitUntil(60) { !onMainValue { t.volumeOpen() || t.busy() } }

        var err: Int32 = 0
        guard let h = VcMobileBridge.open(path: vol.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
            XCTFail("volume still opens after close during copy: \(err)")
            return
        }
        if let entry = VcMobileBridge.listRoot(h).first(where: { $0.name == "BIG.BIN" }) {
            XCTAssertEqual(entry.size, 64 << 20, "no partial file left")
        }
        VcMobileBridge.close(h)
    }

    // MARK: helpers (same as the other session tests)

    private func waitReady() {
        let deadline = Date().addingTimeInterval(20)
        while Date() < deadline {
            if VcPortTesting.shared.ready { return }
            pump(0.1)
        }
        XCTFail("ContentView session hooks were not ready")
    }

    private func waitUntil(_ timeout: TimeInterval, _ pred: () -> Bool) {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if pred() { return }
            pump(0.2)
        }
        XCTFail("Timed out. Last status: '\(VcPortTesting.shared.status())' entries: \(VcPortTesting.shared.entryNames())")
    }

    private func pump(_ seconds: TimeInterval) {
        RunLoop.current.run(until: Date().addingTimeInterval(seconds))
    }

    private func onMain(_ body: () -> Void) {
        if Thread.isMainThread { body() } else { DispatchQueue.main.sync(execute: body) }
    }

    private func onMainValue<T>(_ body: () -> T) -> T {
        if Thread.isMainThread { return body() }
        return DispatchQueue.main.sync(execute: body)
    }
}
