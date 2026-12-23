import Foundation
import XCTest
@testable import VCPort

/// Medium bundle 2, matching Android WrongEntryTest + EntryNameTest: an
/// action must reach the entry shown, never another.
///  - #78 a folder change clears the selection, and the folder only changes
///        once its listing is in (Up, open folder, path bar).
///  - #74 #35 a listed name holding "/", "\" or ".." is refused before any
///        in-volume or host path is built (natively covered by
///        vc_fs_integrity_test with crafted entries).
///  - #82 an exFAT name with two dots opens, renames and deletes.
final class WrongEntryTests: XCTestCase {
    private let fm = FileManager.default
    private let pw = "wrong-entry-pw-1"

    // MARK: pure rules (EntryName)

    func testOrdinaryAndTwoDotNamesJoin() {
        XCTAssertEqual(EntryName.join("", "a.txt"), "a.txt")
        XCTAssertEqual(EntryName.join("docs", "a.txt"), "docs/a.txt")
        for n in ["a..b", "..lead", "trail..", "...", ".hidden", "ü 📁"] {
            XCTAssertTrue(EntryName.isSafe(n), n)
            XCTAssertEqual(EntryName.join("d", n), "d/\(n)")
        }
    }

    func testSeparatorsDotsAndControlsAreRefused() {
        for n in ["", ".", "..", "ab/cd.txt", "/", "ee\\ff.txt", "..\\..\\x", "../../x",
                  "a\u{0}b", "tab\there", "line\nbreak", "del\u{7f}"] {
            XCTAssertFalse(EntryName.isSafe(n), n)
            XCTAssertNil(EntryName.join("docs", n), n)
            XCTAssertNil(EntryName.join("", n), n)
        }
        XCTAssertEqual(EntryName.parent("a/b"), "a")
        XCTAssertEqual(EntryName.parent("a"), "")
        XCTAssertEqual(EntryName.parent("a..b/c"), "a..b")
    }

    func testTempCopiesStayInsideTheirOwnFolder() {
        let root = fm.temporaryDirectory.appendingPathComponent("entry-root-\(UUID().uuidString)", isDirectory: true)
        try? fm.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: root) }
        for n in ["..", ".", "", "a/b", "..\\x", "ok.txt"] {
            let url = EntryName.tempCopy(named: n, in: root)
            let parent = url.deletingLastPathComponent()
            XCTAssertEqual(parent.deletingLastPathComponent().standardizedFileURL.path,
                           root.standardizedFileURL.path, n)
            XCTAssertTrue(parent.lastPathComponent.hasPrefix("vc-out-"), n)
            XCTAssertEqual(url.lastPathComponent, n == "ok.txt" ? "ok.txt" : "file", n)
        }
        XCTAssertEqual(InAppPreview.safeName(".."), "file")
        XCTAssertEqual(InAppPreview.safeName("."), "file")
    }

    // MARK: app session

    func testUpClearsSelectionAndDeleteDoesNotHitTheParentTwin() {
        start()
        let dir = work("up")
        let vol = makeVolume(dir, "FAT") { h in
            XCTAssertEqual(VcMobileBridge.mkdir(h, parent: "/", name: "sub"), 0)
            XCTAssertEqual(VcMobileBridge.importFile(h, destDir: "/", src: self.src(dir, "a", "root-twin\n").path, destName: "same.txt"), 0)
            XCTAssertEqual(VcMobileBridge.importFile(h, destDir: "sub", src: self.src(dir, "b", "sub-copy\n").path, destName: "same.txt"), 0)
        }
        mount(vol)
        let t = VcPortTesting.shared
        onMain { t.openDir("sub") }
        waitUntil(30, "listing of sub") { onMainValue { t.dirPath() == "sub" && t.entryNames() == ["same.txt"] } }
        onMain { t.selectNames(["same.txt"]) }
        onMain { t.goParent() }
        waitUntil(30, "back at root") { onMainValue { t.dirPath() == "" && t.entryNames().contains("sub") } }
        XCTAssertEqual(onMainValue { t.selectedNames() }, [], "Up clears the selection (#78)")
        onMain { t.deleteSelected() }
        waitStatus("Tap a file or folder", 30)
        XCTAssertTrue(onMainValue { t.entryNames() }.contains("same.txt"), "root same.txt still listed")
        let out = dir.appendingPathComponent("root-out.txt")
        XCTAssertTrue(onMainValue { t.exportNamed("same.txt", out) })
        XCTAssertEqual(try? String(contentsOf: out, encoding: .utf8), "root-twin\n", "root same.txt untouched")
        onMain { t.openDir("sub") }
        waitUntil(30, "into sub again") { onMainValue { t.dirPath() == "sub" } }
        onMain { t.selectNames(["same.txt"]) }
        onMain { t.goToPath("") }
        waitUntil(30, "path bar to root") { onMainValue { t.dirPath() == "" && t.entryNames().contains("sub") } }
        XCTAssertEqual(onMainValue { t.selectedNames() }, [], "path bar clears the selection")
        dismount()
    }

    func testFailedListingKeepsTheFolderAndRows() {
        start()
        let dir = work("fail")
        let vol = makeVolume(dir, "FAT") { h in
            XCTAssertEqual(VcMobileBridge.importFile(h, destDir: "/", src: self.src(dir, "a", "keep\n").path, destName: "keep.txt"), 0)
        }
        mount(vol)
        let t = VcPortTesting.shared
        waitUntil(30, "root listed") { onMainValue { t.entryNames().contains("keep.txt") } }
        onMain { t.selectNames(["keep.txt"]) }
        onMain { t.goToPath("no-such-folder") }
        waitStatus("Could not", 30)
        XCTAssertEqual(onMainValue { t.dirPath() }, "", "folder unchanged after a failed listing")
        XCTAssertEqual(onMainValue { t.entryNames() }, ["keep.txt"])
        XCTAssertEqual(onMainValue { t.selectedNames() }, [], "selection cleared on any folder change")
        dismount()
    }

    func testExfatTwoDotNamesWork() {
        start()
        let dir = work("dots")
        let vol = makeVolume(dir, "exFAT") { h in
            XCTAssertEqual(VcMobileBridge.mkdir(h, parent: "/", name: "a..b"), 0)
            XCTAssertEqual(VcMobileBridge.importFile(h, destDir: "a..b", src: self.src(dir, "a", "dots\n").path, destName: "x..y.txt"), 0)
        }
        mount(vol)
        let t = VcPortTesting.shared
        onMain { t.openDir("a..b") }
        waitUntil(30, "opened a..b (#82)") { onMainValue { t.dirPath() == "a..b" && t.entryNames() == ["x..y.txt"] } }
        let out = dir.appendingPathComponent("exported.txt")
        XCTAssertTrue(onMainValue { t.exportNamed("x..y.txt", out) })
        XCTAssertEqual(try? String(contentsOf: out, encoding: .utf8), "dots\n")
        onMain { t.selectNames(["x..y.txt"]) }
        onMain { t.renameSelected("z..w.txt") }
        waitStatus("Renamed x..y.txt", 60)
        XCTAssertEqual(onMainValue { t.entryNames() }, ["z..w.txt"])
        onMain { t.selectNames(["z..w.txt"]) }
        onMain { t.deleteSelected() }
        waitStatus("Deleted z..w.txt", 60)
        XCTAssertEqual(onMainValue { t.entryNames() }, [])
        onMain { t.goParent() }
        waitUntil(30, "root") { onMainValue { t.dirPath() == "" && t.entryNames().contains("a..b") } }
        onMain { t.selectNames(["a..b"]) }
        onMain { t.deleteSelected() }
        waitStatus("Deleted a..b", 60)
        XCTAssertFalse(onMainValue { t.entryNames() }.contains("a..b"))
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
        let dir = docs.appendingPathComponent("ui-entry-\(name)", isDirectory: true)
        try? fm.removeItem(at: dir)
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    private func src(_ dir: URL, _ name: String, _ body: String) -> URL {
        let url = dir.appendingPathComponent(name)
        try? body.write(to: url, atomically: true, encoding: .utf8)
        return url
    }

    /// Build the volume natively, before the app sees it.
    private func makeVolume(_ dir: URL, _ fs: String, _ fill: (OpaquePointer) -> Void) -> URL {
        let t = VcPortTesting.shared
        VcMobileBridge.resetEntropy()
        onMain { t.fillEntropy() }
        let vol = dir.appendingPathComponent("entry-\(fs).hc")
        XCTAssertEqual(
            0,
            VcMobileBridge.createVolume(
                path: vol.path, password: pw, pim: 1, sizeBytes: 4 << 20,
                cipher: "AES", kdf: "HMAC-SHA-512", keyfiles: [], filesystem: fs
            ),
            "create \(fs) volume"
        )
        var err: Int32 = 0
        guard let h = VcMobileBridge.open(path: vol.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
            XCTFail("open to fill (\(err))")
            return vol
        }
        fill(h)
        VcMobileBridge.flush(h)
        VcMobileBridge.close(h)
        return vol
    }

    private func mount(_ vol: URL) {
        let t = VcPortTesting.shared
        onMain { t.selectTab(0) }
        onMain { t.pickContainer(vol) }
        waitUntil(60, "copy-in") {
            onMainValue {
                !t.busy() && (t.containerCachePath().map { FileManager.default.isReadableFile(atPath: $0) } ?? false)
            }
        }
        onMain { t.setVolumePassword(pw) }
        onMain { t.setVolumePim("1") }
        onMain { t.openVolume() }
        waitUntil(120, "mount") { onMainValue { t.volumeOpen() && !t.busy() } }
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
