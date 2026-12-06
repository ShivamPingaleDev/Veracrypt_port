import CryptoKit
import Foundation
import XCTest
@testable import VCPort

/// Second round of the UI-session walk, matching Android MoreCasesUiWalkTest:
///  - a folder with 150 files on FAT and exFAT lists them all (exFAT folders
///    used to stop at ~32 files; FAT 8.3 tails used to repeat after ~99),
///  - a file bigger than the free space fails cleanly with no partial entry,
///  - read-only open leaves the container byte-for-byte unchanged,
///  - wrong password, then the right one,
///  - accented names are stored precomposed (NFC).
final class MoreCasesWalkTests: XCTestCase {
    private let fm = FileManager.default

    private func work(_ name: String) -> URL {
        let docs = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let dir = docs.appendingPathComponent("ui-more-\(name)", isDirectory: true)
        try? fm.removeItem(at: dir)
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    private func makeVolume(_ dir: URL, _ name: String, _ pw: String, fs: String, mib: UInt64) -> URL {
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

    private func select(_ vol: URL, readOnly: Bool = false) {
        let t = VcPortTesting.shared
        onMain { t.selectTab(0) }
        onMain { t.selectContainer(vol) }
        onMain { t.setReadOnly(readOnly) }
    }

    private func typeAndOpen(_ pw: String) {
        let t = VcPortTesting.shared
        onMain { t.setVolumePassword(pw) }
        onMain { t.setVolumePim("1") }
        onMain { t.openVolume() }
    }

    private func openThroughUi(_ vol: URL, _ pw: String, readOnly: Bool = false) {
        let t = VcPortTesting.shared
        select(vol, readOnly: readOnly)
        typeAndOpen(pw)
        waitUntil(120) { onMainValue { t.volumeOpen() && !t.busy() } }
    }

    private func dismount() {
        let t = VcPortTesting.shared
        onMain { t.lockSession() }
        waitUntil(60) { !onMainValue { t.volumeOpen() || t.busy() } }
    }

    private func start() {
        continueAfterFailure = false
        waitReady()
        let t = VcPortTesting.shared
        t.skipSystemPickers = true
        onMain { t.lockSession() }
        waitUntil(30) { !onMainValue { t.volumeOpen() || t.busy() } }
        onMain { t.setReadOnly(false) }
    }

    private func sha(_ url: URL) -> String {
        guard let data = try? Data(contentsOf: url) else { return "missing" }
        return SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    func testFolderWith150FilesFat() { folderWith150Files(fs: "FAT") }

    func testFolderWith150FilesExfat() { folderWith150Files(fs: "exFAT") }

    private func folderWith150Files(fs: String) {
        start()
        let t = VcPortTesting.shared
        let dir = work("many-\(fs)")
        let pw = "many-files-ok"
        let vol = makeVolume(dir, "many-\(fs).hc", pw, fs: fs, mib: 32)
        // Fill it before the UI opens it: same native code the app uses.
        var err: Int32 = 0
        guard let h = VcMobileBridge.open(path: vol.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
            XCTFail("seed open \(err)")
            return
        }
        let src = dir.appendingPathComponent("one.txt")
        try? Data("x\n".utf8).write(to: src)
        XCTAssertEqual(0, VcMobileBridge.mkdir(h, parent: "/", name: "Docs"))
        for i in 0..<150 {
            let rc = VcMobileBridge.importFile(h, destDir: "/Docs", src: src.path,
                                               destName: String(format: "grown file %03d with a longer name.txt", i))
            XCTAssertEqual(0, rc, "\(fs) import #\(i) into a folder")
            if rc != 0 { break }
        }
        VcMobileBridge.close(h)

        openThroughUi(vol, pw)
        onMain { t.selectTab(2) }
        onMain { t.openDir("Docs") }
        waitUntil(20) { onMainValue { t.entryNames() }.count == 150 }
        let names = onMainValue { t.entryNames() }
        XCTAssertEqual(Set(names).count, 150, "\(fs) names are unique")
        let out = dir.appendingPathComponent("last.txt")
        XCTAssertTrue(onMainValue { t.exportNamed("grown file 149 with a longer name.txt", out) })
        XCTAssertEqual(try? Data(contentsOf: out), Data("x\n".utf8))
        onMain { t.goParent() }
        dismount()
    }

    func testFileBiggerThanFreeSpaceFailsCleanly() {
        start()
        let t = VcPortTesting.shared
        for fs in ["FAT", "exFAT"] {
            let dir = work("full-\(fs)")
            let pw = "full-volume-ok"
            let vol = makeVolume(dir, "full-\(fs).hc", pw, fs: fs, mib: 4)
            openThroughUi(vol, pw)
            let big = dir.appendingPathComponent("TOO_BIG.BIN")
            fm.createFile(atPath: big.path, contents: nil)
            let h = try! FileHandle(forWritingTo: big)
            try? h.truncate(atOffset: 6 << 20)
            try? h.close()
            onMain { t.selectTab(2) }
            onMain { t.importFiles([big]) }
            pump(0.5)
            waitUntil(120) { !onMainValue { t.busy() } }
            XCTAssertFalse(onMainValue { t.entryNames() }.contains { $0.contains("TOO_BIG") },
                           "\(fs): no entry for a file that did not fit")
            let fits = dir.appendingPathComponent("FITS.BIN")
            try? Data(repeating: 3, count: 1 << 20).write(to: fits)
            onMain { t.importFiles([fits]) }
            waitUntil(60) { onMainValue { t.entryNames() }.contains("FITS.BIN") && !onMainValue { t.busy() } }
            dismount()
            var err: Int32 = 0
            guard let r = VcMobileBridge.open(path: vol.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
                XCTFail("\(fs) volume still opens: \(err)")
                return
            }
            let root = VcMobileBridge.listRoot(r).map(\.name)
            XCTAssertFalse(root.contains { $0.contains("TOO_BIG") }, "\(fs): TOO_BIG absent after reopen")
            XCTAssertTrue(root.contains("FITS.BIN"), "\(fs): FITS present after reopen")
            VcMobileBridge.close(r)
        }
    }

    func testReadOnlyOpenLeavesContainerUnchanged() {
        start()
        let t = VcPortTesting.shared
        let dir = work("read-only")
        let pw = "read-only-ok"
        let vol = makeVolume(dir, "ro.hc", pw, fs: "FAT", mib: 8)
        let before = sha(vol)
        openThroughUi(vol, pw, readOnly: true)
        let note = dir.appendingPathComponent("NOTE.TXT")
        try? Data("must-not-land\n".utf8).write(to: note)
        onMain { t.selectTab(2) }
        onMain { t.importFiles([note]) }
        pump(0.5)
        waitUntil(60) { !onMainValue { t.busy() } }
        XCTAssertFalse(onMainValue { t.entryNames() }.contains("NOTE.TXT"), "read-only volume takes no new file")
        dismount()
        onMain { t.setReadOnly(false) }
        XCTAssertEqual(before, sha(vol), "read-only open changes no byte of the container")
    }

    func testWrongPasswordThenRight() {
        start()
        let t = VcPortTesting.shared
        let dir = work("wrong-pw")
        let pw = "the-right-password"
        let vol = makeVolume(dir, "pw.hc", pw, fs: "exFAT", mib: 8)
        select(vol)
        waitUntil(10, "container selected") { onMainValue { t.containerName() } == "pw.hc" }
        typeAndOpen("the-wrong-password")
        waitUntil(120, "wrong password reported") {
            onMainValue { t.status() }.contains("Wrong password") && !onMainValue { t.busy() }
        }
        XCTAssertFalse(onMainValue { t.volumeOpen() })
        let kept = onMainValue { t.containerName() }
        print("after wrong password: container='\(kept)' status='\(onMainValue { t.status() })'")
        XCTAssertFalse(kept.isEmpty, "a wrong password keeps the selected container")
        typeAndOpen(pw)
        waitUntil(120, "right password opens") { onMainValue { t.volumeOpen() && !t.busy() } }
        dismount()
    }

    func testAccentedNamesStoredPrecomposed() {
        start()
        let t = VcPortTesting.shared
        let dir = work("nfc")
        let pw = "nfc-names-ok"
        let vol = makeVolume(dir, "nfc.hc", pw, fs: "exFAT", mib: 8)
        openThroughUi(vol, pw)
        // Write the source file under a decomposed name on purpose.
        let nfd = "Cafe\u{0301} Ü\u{0308}ber.txt".decomposedStringWithCanonicalMapping
        let src = dir.appendingPathComponent(nfd)
        try? Data("nfc-ok\n".utf8).write(to: src)
        onMain { t.selectTab(2) }
        onMain { t.importFiles([src]) }
        waitUntil(30) { !onMainValue { t.entryNames() }.isEmpty && !onMainValue { t.busy() } }
        let listed = onMainValue { t.entryNames() }.first ?? ""
        let nfc = nfd.precomposedStringWithCanonicalMapping
        XCTAssertEqual(Array(listed.unicodeScalars), Array(nfc.unicodeScalars),
                       "listed as \(listed.unicodeScalars.map { String($0.value, radix: 16) })")
        let out = dir.appendingPathComponent("out.txt")
        XCTAssertTrue(onMainValue { t.exportNamed(nfc, out) }, "export by the precomposed name")
        dismount()
    }

    // MARK: helpers

    private func waitReady() {
        let deadline = Date().addingTimeInterval(20)
        while Date() < deadline {
            if VcPortTesting.shared.ready { return }
            pump(0.1)
        }
        XCTFail("ContentView session hooks were not ready")
    }

    private func waitUntil(_ timeout: TimeInterval, _ what: String = "", _ pred: () -> Bool) {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if pred() { return }
            pump(0.2)
        }
        XCTFail("Timed out waiting for \(what.isEmpty ? "condition" : what). Last status: '\(VcPortTesting.shared.status())' " +
                "container: '\(VcPortTesting.shared.containerName())' entries: \(VcPortTesting.shared.entryNames().count)")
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
