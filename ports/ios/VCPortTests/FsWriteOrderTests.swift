import Foundation
import XCTest
@testable import VCPort

/// Medium bundle 3, matching Android FsWriteOrderTest: FAT/exFAT silent
/// corruption (#22 #50 #51 #70 #84). Write ordering, rollback and
/// whole-folder reads are native and fault-tested on the host
/// (vc_fs_faults_test: every write, crash point, flush and read of each
/// operation, checked by an independent walker and fsck). This runs the
/// phone build of that code: a folder grows over many clusters, takes
/// renames to longer names, deletes and an rmdir, then is reopened and read
/// back byte for byte on FAT and exFAT. It also checks the text the app shows
/// for the new code -12 (folder damaged, nothing changed).
final class FsWriteOrderTests: XCTestCase {
    private let fm = FileManager.default
    private let pw = "write-order-pw-1"

    private func work(_ name: String) -> URL {
        let docs = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let dir = docs.appendingPathComponent("fs-order-\(name)", isDirectory: true)
        try? fm.removeItem(at: dir)
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    private func open(_ vol: URL) -> OpaquePointer? {
        var err: Int32 = 0
        let h = VcMobileBridge.open(path: vol.path, password: pw, pim: 1, keyfiles: [], error: &err)
        XCTAssertNotNil(h, "open \(vol.lastPathComponent) (\(err))")
        return h
    }

    private func churn(_ fs: String) {
        waitReady()
        let dir = work(fs)
        defer { try? fm.removeItem(at: dir) }
        VcMobileBridge.resetEntropy()
        onMain { VcPortTesting.shared.fillEntropy() }
        let vol = dir.appendingPathComponent("order-\(fs).hc")
        XCTAssertEqual(0, VcMobileBridge.createVolume(
            path: vol.path, password: pw, pim: 1, sizeBytes: 4 << 20,
            cipher: "AES", kdf: "HMAC-SHA-512", keyfiles: [], filesystem: fs), "create \(fs)")
        guard var h = open(vol) else { return }
        var expected: [String: String] = [:]
        XCTAssertEqual(VcMobileBridge.mkdir(h, parent: "/", name: "G"), 0)
        let count = 120
        let src = dir.appendingPathComponent("src")
        for i in 0..<count {
            let name = String(format: "file %03d with a longer name.txt", i)
            let body = String(repeating: "body-\(fs)-\(i)\n", count: 1 + i % 5)
            try? body.write(to: src, atomically: true, encoding: .utf8)
            XCTAssertEqual(VcMobileBridge.importFile(h, destDir: "G", src: src.path, destName: name), 0, "import \(name)")
            expected[name] = body
        }
        XCTAssertEqual(VcMobileBridge.mkdir(h, parent: "G", name: "inner"), 0)
        for i in stride(from: 0, to: count, by: 3) {
            let old = String(format: "file %03d with a longer name.txt", i)
            let neu = String(format: "renamed %03d to an even longer name than before so it needs more slots.txt", i)
            XCTAssertEqual(VcMobileBridge.renameFile(h, path: "G/\(old)", newName: neu), 0, "rename \(old)")
            expected[neu] = expected.removeValue(forKey: old)
        }
        for i in stride(from: 1, to: count, by: 3) {
            let name = String(format: "file %03d with a longer name.txt", i)
            XCTAssertEqual(VcMobileBridge.deleteFile(h, path: "G/\(name)"), 0, "delete \(name)")
            expected.removeValue(forKey: name)
        }
        XCTAssertEqual(VcMobileBridge.rmdir(h, path: "G/inner"), 0, "rmdir inner")
        VcMobileBridge.flush(h)
        VcMobileBridge.close(h)

        guard let h2 = open(vol) else { return }
        h = h2
        defer { VcMobileBridge.close(h) }
        switch VcMobileBridge.listDir(h, path: "G") {
        case .failure(let e):
            XCTFail("\(fs) list G failed (\(e.rawValue))")
        case .success(let rows):
            XCTAssertEqual(Set(rows.map(\.name)), Set(expected.keys), "\(fs) folder lists exactly what is left")
            XCTAssertFalse(rows.contains { $0.isDir }, "\(fs) no folders left in G")
        }
        let out = dir.appendingPathComponent("out")
        for (name, body) in expected {
            XCTAssertEqual(VcMobileBridge.exportFile(h, name: "G/\(name)", dest: out.path), 0, "export \(name)")
            XCTAssertEqual(try? String(contentsOf: out, encoding: .utf8), body, "\(fs) content of \(name)")
        }
        XCTAssertNotEqual(VcMobileBridge.renameFile(h, path: "G/file 001 with a longer name.txt", newName: "x.txt"), 0,
                          "\(fs) a name that is gone stays gone")
    }

    func testFatFolderChurnReadsBackAfterReopen() { churn("FAT") }

    func testExfatFolderChurnReadsBackAfterReopen() { churn("exFAT") }

    func testDamagedFolderCodeSaysNothingChanged() {
        waitReady()
        let t = VcPortTesting.shared
        let texts = onMainValue {
            [t.listErrorText(-12), t.importErrorText("x.txt", -12), t.extractErrorText("x.txt", -12)]
        }
        for text in texts {
            XCTAssertTrue(text.contains("damaged"), text)
            XCTAssertTrue(text.hasSuffix("(code -12)"), text)
        }
        XCTAssertTrue(texts[0].contains("Nothing was changed"), texts[0])
        XCTAssertTrue(texts[1].contains("nothing was changed"), texts[1])
    }

    private func waitReady() {
        let deadline = Date().addingTimeInterval(20)
        while Date() < deadline {
            if VcPortTesting.shared.ready { return }
            RunLoop.current.run(until: Date().addingTimeInterval(0.1))
        }
        XCTFail("ContentView session hooks were not ready")
    }

    private func onMain(_ body: () -> Void) {
        if Thread.isMainThread { body() } else { DispatchQueue.main.sync(execute: body) }
    }

    private func onMainValue<T>(_ body: () -> T) -> T {
        if Thread.isMainThread { return body() }
        return DispatchQueue.main.sync(execute: body)
    }
}
