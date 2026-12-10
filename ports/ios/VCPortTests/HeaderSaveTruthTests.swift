import CryptoKit
import Foundation
import XCTest
@testable import VCPort

/// Medium bundle 1, matching Android HeaderSaveTruthTest: the app must not
/// report a save or password result that did not happen. Containers here
/// are picked "through Files" (copied into app storage, saved back by
/// ContainerSync); a Documents folder stands in for the drive.
///  - #44 a password change reaches the picked file before "Changed"; a
///        failed save says so and the old password still opens the file.
///  - #64 a file received while a volume is mounted does not inherit the
///        mounted volume's remembered password.
///  - #55 rename, delete and wipe free space save to the picked file at once.
final class HeaderSaveTruthTests: XCTestCase {
    private let fm = FileManager.default

    // MARK: pure rules (HeaderCommit)

    func testSuccessOnlyWhenThePickedFileWasSaved() {
        XCTAssertEqual(HeaderCommit.result(nativeRc: 0, needsWriteBack: true, save: .replaced), .saved)
        XCTAssertEqual(HeaderCommit.result(nativeRc: 0, needsWriteBack: true, save: .patched(2)), .saved)
        for bad: ContainerSync.Outcome in [.driveMissing, .changedElsewhere, .failed, .partlyWritten, .verifyFailed] {
            let r = HeaderCommit.result(nativeRc: 0, needsWriteBack: true, save: bad)
            XCTAssertEqual(r, .notSaved(bad))
            XCTAssertFalse(r.succeeded)
            let msg = HeaderCommit.notSaved(bad)
            XCTAssertTrue(msg.hasPrefix("Header not changed"), msg)
            XCTAssertTrue(msg.contains("old password"), msg)
        }
        XCTAssertFalse(HeaderCommit.result(nativeRc: 0, needsWriteBack: true, save: nil).succeeded)
        XCTAssertEqual(HeaderCommit.result(nativeRc: 0, needsWriteBack: false, save: nil), .direct)
        XCTAssertEqual(HeaderCommit.result(nativeRc: -2, needsWriteBack: true, save: .replaced), .nativeFailed)
    }

    func testRememberedSecretOnlyForItsOwnContainer() {
        let a = HeaderCommit.key(URL(fileURLWithPath: "/drive/a.hc"))
        let b = HeaderCommit.key(URL(fileURLWithPath: "/drive/b.hc"))
        XCTAssertTrue(HeaderCommit.secretApplies(rememberedFor: a, selected: a))
        XCTAssertFalse(HeaderCommit.secretApplies(rememberedFor: a, selected: b))
        XCTAssertFalse(HeaderCommit.secretApplies(rememberedFor: "", selected: ""))
        XCTAssertEqual(HeaderCommit.key(URL(fileURLWithPath: "/drive/./a.hc")), a)
    }

    // MARK: app session

    func testPasswordChangeReachesPickedFileBeforeSuccess() {
        start()
        let dir = work("change")
        let vol = makeVolume(dir, "picked.hc", "truth-old-1")
        pick(vol)
        let t = VcPortTesting.shared
        onMain { t.setVolumePassword("truth-old-1") }
        onMain { t.setVolumePim("1") }
        changePassword(to: "truth-new-1")
        waitStatus("Changed volume password", 120)
        XCTAssertTrue(opens(vol, "truth-new-1"), "picked file opens with the new password")
        XCTAssertFalse(opens(vol, "truth-old-1"), "picked file rejects the old password")
    }

    func testPasswordChangeWhileMountedSavesFirst() {
        start()
        let dir = work("change-mounted")
        let vol = makeVolume(dir, "mounted.hc", "truth-old-2")
        pick(vol)
        openSelected("truth-old-2")
        let t = VcPortTesting.shared
        let note = dir.appendingPathComponent("note.txt")
        try? "kept\n".write(to: note, atomically: true, encoding: .utf8)
        onMain { t.importFiles([note]) }
        waitUntil(30, "import") { onMainValue { t.entryNames().contains { $0.caseInsensitiveCompare("note.txt") == .orderedSame } && !t.busy() } }
        // Form is wiped after mount; the remembered secret belongs to this container.
        changePassword(to: "truth-new-2")
        waitStatus("Changed volume password", 180)
        XCTAssertEqual(onMainValue { t.mountedCount() }, 0)
        XCTAssertTrue(opens(vol, "truth-new-2"))
        XCTAssertFalse(opens(vol, "truth-old-2"))
        XCTAssertTrue(listing(vol, "truth-new-2").contains { $0.caseInsensitiveCompare("note.txt") == .orderedSame },
                      "edit made while mounted was saved before the header change")
    }

    func testFailedSaveKeepsOldPasswordAndSaysSo() throws {
        start()
        let dir = work("changed-elsewhere")
        let vol = makeVolume(dir, "busy.hc", "truth-old-3")
        pick(vol)
        let t = VcPortTesting.shared
        onMain { t.setVolumePassword("truth-old-3") }
        onMain { t.setVolumePim("1") }
        // Another app writes into the data area after the copy-in, so the
        // save must refuse (changedElsewhere) and nothing may be written.
        let size = try fm.attributesOfItem(atPath: vol.path)[.size] as! UInt64
        let h = try FileHandle(forUpdating: vol)
        try h.seek(toOffset: size / 2)
        try h.write(contentsOf: Data(repeating: 0x5A, count: 4096))
        try h.close()
        let before = sha(vol)
        changePassword(to: "truth-new-3")
        waitStatus("Header not changed", 120)
        XCTAssertFalse(onMainValue { t.status() }.contains("Changed volume password"))
        XCTAssertEqual(sha(vol), before, "picked file untouched")
        XCTAssertTrue(opens(vol, "truth-old-3"), "old password still opens the picked file")
        XCTAssertFalse(opens(vol, "truth-new-3"))
    }

    func testReceivedFileDoesNotInheritMountedSecret() {
        start()
        let dir = work("incoming")
        let volA = makeVolume(dir, "a.hc", "truth-a")
        let volB = makeVolume(dir, "b.hc", "truth-b")
        let shaB = sha(volB)
        pick(volA)
        openSelected("truth-a")
        let t = VcPortTesting.shared
        onMain { t.receiveFile(volB) }
        waitStatus("Received", 60)
        XCTAssertEqual(onMainValue { t.mountedCount() }, 1, "mounted volume stays open")
        changePassword(to: "truth-hijack")
        waitStatus("Enter the current password", 30)
        XCTAssertEqual(onMainValue { t.mountedCount() }, 1, "mounted volume still open")
        XCTAssertEqual(sha(volB), shaB, "received file untouched")
        XCTAssertTrue(opens(volB, "truth-b"))
        XCTAssertFalse(opens(volB, "truth-hijack"))
        dismount()
        XCTAssertTrue(opens(volA, "truth-a"))
    }

    func testRenameDeleteWipeSaveToPickedFileAtOnce() {
        start()
        let dir = work("autosave")
        let vol = makeVolume(dir, "edits.hc", "truth-edit")
        pick(vol)
        openSelected("truth-edit")
        let t = VcPortTesting.shared
        guard let cachePath = onMainValue({ t.containerCachePath() }) else { return XCTFail("no app copy") }
        let cache = URL(fileURLWithPath: cachePath)
        XCTAssertNotEqual(cache.standardizedFileURL.path, vol.standardizedFileURL.path, "mounted from an app copy")
        let a = dir.appendingPathComponent("a.txt")
        let b = dir.appendingPathComponent("b.txt")
        try? String(repeating: "payload\n", count: 2000).write(to: a, atomically: true, encoding: .utf8)
        try? String(repeating: "payload\n", count: 2000).write(to: b, atomically: true, encoding: .utf8)
        onMain { t.importFiles([a, b]) }
        waitUntil(60, "imports") { onMainValue { t.entryNames().count >= 2 && !t.busy() } }
        let names = onMainValue { t.entryNames() }
        let aName = names.first { $0.caseInsensitiveCompare("a.txt") == .orderedSame } ?? "a.txt"
        let bName = names.first { $0.caseInsensitiveCompare("b.txt") == .orderedSame } ?? "b.txt"

        onMain { t.selectNames([aName]) }
        onMain { t.renameSelected("renamed.txt") }
        waitStatus("Renamed", 60)
        XCTAssertFalse(onMainValue { t.status() }.contains("Not saved"), onMainValue { t.status() })
        XCTAssertEqual(sha(cache), sha(vol), "picked file matches the app copy after rename")
        XCTAssertTrue(listing(vol, "truth-edit").contains { $0.caseInsensitiveCompare("renamed.txt") == .orderedSame })

        onMain { t.selectNames([bName]) }
        onMain { t.deleteSelected() }
        waitStatus("Deleted", 60)
        XCTAssertFalse(onMainValue { t.status() }.contains("Not saved"), onMainValue { t.status() })
        XCTAssertEqual(sha(cache), sha(vol), "picked file matches the app copy after delete")
        XCTAssertFalse(listing(vol, "truth-edit").contains { $0.caseInsensitiveCompare("b.txt") == .orderedSame })

        onMain { t.wipeFreeSpace() }
        waitStatus("Wiped unused", 180)
        XCTAssertFalse(onMainValue { t.status() }.contains("Not saved"), onMainValue { t.status() })
        XCTAssertEqual(sha(cache), sha(vol), "picked file matches the app copy after wipe")
        dismount()
    }

    // MARK: helpers

    private func start() {
        continueAfterFailure = false
        waitReady()
        let t = VcPortTesting.shared
        t.skipSystemPickers = true
        onMain { t.lockSession() }
        waitUntil(30, "idle") { !onMainValue { t.volumeOpen() || t.busy() } }
        onMain { t.setReadOnly(false) }
        onMain { t.clearKeyfiles() }
    }

    private func work(_ name: String) -> URL {
        let docs = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let dir = docs.appendingPathComponent("ui-truth-\(name)", isDirectory: true)
        try? fm.removeItem(at: dir)
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    private func makeVolume(_ dir: URL, _ name: String, _ pw: String) -> URL {
        let t = VcPortTesting.shared
        VcMobileBridge.resetEntropy()
        onMain { t.fillEntropy() }
        let vol = dir.appendingPathComponent(name)
        XCTAssertEqual(
            0,
            VcMobileBridge.createVolume(
                path: vol.path, password: pw, pim: 1, sizeBytes: 4 << 20,
                cipher: "AES", kdf: "HMAC-SHA-512", keyfiles: [], filesystem: "FAT"
            ),
            "create volume"
        )
        return vol
    }

    private func pick(_ vol: URL) {
        let t = VcPortTesting.shared
        onMain { t.selectTab(0) }
        onMain { t.pickContainer(vol) }
        waitUntil(60, "copy-in") {
            onMainValue {
                !t.busy() && (t.containerCachePath().map { FileManager.default.isReadableFile(atPath: $0) } ?? false)
            }
        }
        let cache = onMainValue { t.containerCachePath() } ?? ""
        XCTAssertNotEqual(URL(fileURLWithPath: cache).standardizedFileURL.path, vol.standardizedFileURL.path,
                          "the app works on a copy, not the picked file")
    }

    private func openSelected(_ pw: String) {
        let t = VcPortTesting.shared
        onMain { t.setVolumePassword(pw) }
        onMain { t.setVolumePim("1") }
        onMain { t.openVolume() }
        waitUntil(120, "mount") { onMainValue { t.volumeOpen() && !t.busy() } }
    }

    private func changePassword(to pw: String) {
        let t = VcPortTesting.shared
        onMain { t.selectTab(3) }
        onMain { t.setNewPassword(pw) }
        onMain { t.setNewPim("1") }
        onMain { t.changePassword() }
    }

    private func dismount() {
        let t = VcPortTesting.shared
        onMain { t.lockSession() }
        waitUntil(60, "dismount") { !onMainValue { t.volumeOpen() || t.busy() } }
    }

    private func waitStatus(_ text: String, _ timeout: TimeInterval) {
        let t = VcPortTesting.shared
        waitUntil(timeout, "status '\(text)'") {
            onMainValue { !t.busy() && t.status().localizedCaseInsensitiveContains(text) }
        }
    }

    private func opens(_ vol: URL, _ pw: String) -> Bool {
        var err: Int32 = 0
        guard let h = VcMobileBridge.open(path: vol.path, password: pw, pim: 1, keyfiles: [], readOnly: true, error: &err) else {
            return false
        }
        VcMobileBridge.close(h)
        return true
    }

    /// Lists a copy of [vol], so the test never opens the picked file while
    /// the app may still save to it (an open must not count as a change).
    private func listing(_ vol: URL, _ pw: String) -> [String] {
        let copy = fm.temporaryDirectory.appendingPathComponent("truth-listing-\(UUID().uuidString).hc")
        defer { try? fm.removeItem(at: copy) }
        guard (try? fm.copyItem(at: vol, to: copy)) != nil else {
            XCTFail("copy \(vol.lastPathComponent) for listing")
            return []
        }
        var err: Int32 = 0
        guard let h = VcMobileBridge.open(path: copy.path, password: pw, pim: 1, keyfiles: [], readOnly: true, error: &err) else {
            XCTFail("source file opens with \(pw)")
            return []
        }
        defer { VcMobileBridge.close(h) }
        switch VcMobileBridge.listDir(h, path: "/") {
        case .success(let entries): return entries.map(\.name)
        case .failure: return []
        }
    }

    private func sha(_ url: URL) -> String {
        guard let data = try? Data(contentsOf: url) else { return "missing" }
        return SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    private func waitReady() {
        let deadline = Date().addingTimeInterval(20)
        while Date() < deadline {
            if VcPortTesting.shared.ready { return }
            pump(0.1)
        }
        XCTFail("ContentView session hooks were not ready")
    }

    private func waitUntil(_ timeout: TimeInterval, _ what: String, _ pred: () -> Bool) {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if pred() { return }
            pump(0.2)
        }
        XCTFail("Timed out waiting for \(what). Last status: '\(VcPortTesting.shared.status())'")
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
