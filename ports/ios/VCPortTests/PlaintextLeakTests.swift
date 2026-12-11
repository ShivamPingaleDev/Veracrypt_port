import Foundation
import PDFKit
import UIKit
import XCTest
@testable import VCPort

/// Medium bundle 4 (plaintext leaks), matching Android PlaintextLeakTest +
/// PreviewBudgetTest:
///  - #29 a preview over the cap never writes plaintext; a large plaintext
///        temp is overwritten, not only unlinked.
///  - #60 Dismount clears the generated password this app copied, and only it.
///  - #65 a copy made while the preview is in front is cleared when it closes;
///        the PDF view cannot copy.
///  - #31 PDF links that leave the app are removed before display.
///  - #30 image and PDF sizes are checked before anything is decoded.
///  - #20 a cover window goes over every window, sheets included, when the
///        scene stops being active.
final class PlaintextLeakTests: XCTestCase {
    private let fm = FileManager.default
    private let pw = "plaintext-leak-pw-1"

    // MARK: #29

    func testPreviewOverCapWritesNothing() throws {
        fillEntropy()
        let work = scratch("leak-cap")
        let volume = work.appendingPathComponent("cap.hc")
        XCTAssertEqual(0, VcMobileBridge.createVolume(
            path: volume.path, password: pw, pim: 1, sizeBytes: 80 * 1024 * 1024,
            cipher: "AES", kdf: "HMAC-SHA-512", keyfiles: [], filesystem: "exFAT"))
        var err: Int32 = 0
        guard let handle = VcMobileBridge.open(path: volume.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
            return XCTFail("open: \(err)")
        }
        defer { VcMobileBridge.close(handle) }
        let big = work.appendingPathComponent("BIG.TXT")
        try writePattern(big, bytes: Int(InAppPreview.maxBytes) + 4096)
        XCTAssertEqual(0, VcMobileBridge.importFile(handle, destDir: "/", src: big.path, destName: "BIG.TXT"))
        try? fm.removeItem(at: big)

        let result = InAppPreview.materializeResult(handle: handle, volumePath: "BIG.TXT", name: "BIG.TXT")
        XCTAssertNil(result.url)
        XCTAssertEqual(result.rc, InAppPreview.rcTooLarge)
        let previewDir = fm.temporaryDirectory.appendingPathComponent("preview", isDirectory: true)
        let left = (try? fm.contentsOfDirectory(atPath: previewDir.path)) ?? []
        XCTAssertTrue(left.isEmpty, "nothing of the over-cap file is on disk: \(left)")

        let small = work.appendingPathComponent("SMALL.TXT")
        try Data("under the cap\n".utf8).write(to: small)
        XCTAssertEqual(0, VcMobileBridge.importFile(handle, destDir: "/", src: small.path, destName: "SMALL.TXT"))
        let ok = InAppPreview.materializeResult(handle: handle, volumePath: "SMALL.TXT", name: "SMALL.TXT")
        XCTAssertNotNil(ok.url)
        XCTAssertEqual(ok.rc, 0)
        InAppPreview.wipe()
        XCTAssertFalse(fm.fileExists(atPath: previewDir.path))
        try? fm.removeItem(at: work)
    }

    func testLargePlaintextIsOverwrittenNotOnlyUnlinked() throws {
        let work = scratch("leak-wipe")
        let file = work.appendingPathComponent("plain.bin")
        let size = PanicShred.overwriteCap + 3 * 1024 * 1024
        try writePattern(file, bytes: size)
        // A reader that holds the file open sees what the disk holds after
        // the name is gone.
        let reader = try FileHandle(forReadingFrom: file)
        defer { try? reader.close() }
        PlainWipe.wipe(file)
        XCTAssertFalse(fm.fileExists(atPath: file.path), "the name is gone at once")
        let deadline = Date().addingTimeInterval(30)
        var zero = false
        while Date() < deadline && !zero {
            try reader.seek(toOffset: UInt64(size - 4096))
            let tail = try reader.read(upToCount: 4096) ?? Data()
            try reader.seek(toOffset: 0)
            let head = try reader.read(upToCount: 4096) ?? Data()
            zero = tail.count == 4096 && head.count == 4096 && tail.allSatisfy { $0 == 0 } && head.allSatisfy { $0 == 0 }
            if !zero { RunLoop.current.run(until: Date().addingTimeInterval(0.2)) }
        }
        XCTAssertTrue(zero, "a plaintext temp over 64 MiB is overwritten, not only unlinked")
        try? fm.removeItem(at: work)
    }

    // MARK: #60

    func testDismountClearsOwnCopiedPassword() {
        waitReady()
        let t = VcPortTesting.shared
        onMain { t.selectTab(1) }
        onMain { t.fillEntropy() }
        onMain { t.generateCreatePassword() }
        onMain { t.copyOnce() }
        XCTAssertEqual(UIPasteboard.general.string?.count, 64)
        onMain { t.lockSession() }
        pump(0.5)
        XCTAssertFalse(UIPasteboard.general.hasStrings, "Dismount clears the copied password before its 30 s expiry")

        // Something the person copied afterwards is not ours: left alone.
        onMain { t.fillEntropy() }
        onMain { t.generateCreatePassword() }
        onMain { t.copyOnce() }
        UIPasteboard.general.string = "not from VC Port"
        onMain { t.lockSession() }
        pump(0.5)
        XCTAssertEqual(UIPasteboard.general.string, "not from VC Port")
        UIPasteboard.general.setItems([])
    }

    // MARK: #65

    func testCopyDuringPreviewIsCleared() {
        UIPasteboard.general.setItems([])
        let before = UIPasteboard.general.changeCount
        UIPasteboard.general.string = "copied from the preview"
        SensitivePaste.clearIfChanged(since: before)
        XCTAssertFalse(UIPasteboard.general.hasStrings)
        let view = NoCopyPDFView()
        XCTAssertFalse(view.canPerformAction(#selector(UIResponderStandardEditActions.copy(_:)), withSender: nil))
        XCTAssertFalse(view.canPerformAction(#selector(UIResponderStandardEditActions.selectAll(_:)), withSender: nil))
    }

    // MARK: #31 #30 PDF

    func testPdfExternalLinksAreRemoved() throws {
        let work = scratch("leak-pdf")
        let file = work.appendingPathComponent("links.pdf")
        let doc = try makePdf(pageSize: CGSize(width: 612, height: 792))
        let page = try XCTUnwrap(doc.page(at: 0))
        let web = PDFAnnotation(bounds: CGRect(x: 50, y: 50, width: 200, height: 40), forType: .link, withProperties: nil)
        web.url = URL(string: "https://example.com/leak")
        page.addAnnotation(web)
        let launch = PDFAnnotation(bounds: CGRect(x: 50, y: 120, width: 200, height: 40), forType: .link, withProperties: nil)
        launch.action = PDFActionURL(url: URL(string: "tel:5550100")!)
        page.addAnnotation(launch)
        let inside = PDFAnnotation(bounds: CGRect(x: 50, y: 200, width: 200, height: 40), forType: .link, withProperties: nil)
        inside.action = PDFActionGoTo(destination: PDFDestination(page: page, at: .zero))
        page.addAnnotation(inside)
        XCTAssertTrue(doc.write(to: file))

        let raw = try XCTUnwrap(PDFDocument(url: file))
        XCTAssertTrue(raw.page(at: 0)!.annotations.contains { $0.url != nil || $0.action is PDFActionURL },
                      "the test file really carries an external link")
        let safe = try XCTUnwrap(SafePdf.document(file))
        let left = safe.page(at: 0)!.annotations
        XCTAssertFalse(left.contains { $0.url != nil || $0.action is PDFActionURL || $0.action is PDFActionRemoteGoTo })
        try? fm.removeItem(at: work)
    }

    func testPdfWithAbsurdPageIsRefused() throws {
        let work = scratch("leak-pdf-big")
        let file = work.appendingPathComponent("huge.pdf")
        let doc = try makePdf(pageSize: CGSize(width: 612, height: 792))
        doc.page(at: 0)!.setBounds(CGRect(x: 0, y: 0, width: 200_000, height: 200_000), for: .mediaBox)
        XCTAssertTrue(doc.write(to: file))
        XCTAssertNil(SafePdf.document(file))
        try? fm.removeItem(at: work)
    }

    // MARK: #30 images

    func testImageBudget() throws {
        XCTAssertNil(PreviewBudget.maxEdge(width: 100_000, height: 100_000))
        XCTAssertNil(PreviewBudget.maxEdge(width: 0, height: 10))
        XCTAssertEqual(PreviewBudget.maxEdge(width: 4000, height: 3000), 4000)
        let edge = try XCTUnwrap(PreviewBudget.maxEdge(width: 8000, height: 6000))
        XCTAssertLessThan(edge, 8000)
        let scaledPixels = Int64(edge) * Int64(Double(edge) * 0.75)
        XCTAssertLessThanOrEqual(scaledPixels, PreviewBudget.maxDecodedPixels)

        let work = scratch("leak-img")
        let bomb = work.appendingPathComponent("bomb.png")
        try pngHeaderOnly(width: 100_000, height: 100_000).write(to: bomb)
        XCTAssertLessThan((try bomb.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0, 100)
        XCTAssertNil(InAppPreview.decodeImage(bomb), "a 10-gigapixel declaration is refused before decoding")

        let real = work.appendingPathComponent("real.png")
        let img = UIGraphicsImageRenderer(size: CGSize(width: 64, height: 48)).image { ctx in
            UIColor.systemBlue.setFill()
            ctx.fill(CGRect(x: 0, y: 0, width: 64, height: 48))
        }
        try XCTUnwrap(img.pngData()).write(to: real)
        XCTAssertNotNil(InAppPreview.decodeImage(real))
        try? fm.removeItem(at: work)
    }

    // MARK: #20

    func testPrivacyShieldCoversEveryWindow() throws {
        PrivacyShield.shared.install()
        let scene = try XCTUnwrap(UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }.first)
        onMain {
            NotificationCenter.default.post(name: UIScene.willDeactivateNotification, object: scene)
        }
        pump(0.2)
        XCTAssertTrue(PrivacyShield.shared.isCovering)
        let top = scene.windows.filter { !$0.isHidden }.max { $0.windowLevel < $1.windowLevel }
        XCTAssertNotNil(top)
        XCTAssertGreaterThan(top!.windowLevel, UIWindow.Level.alert, "cover is above sheets and alerts")
        onMain {
            NotificationCenter.default.post(name: UIScene.didActivateNotification, object: scene)
        }
        pump(0.2)
        XCTAssertFalse(PrivacyShield.shared.isCovering)
        XCTAssertFalse(scene.windows.contains { !$0.isHidden && $0.windowLevel > UIWindow.Level.alert })
    }

    // MARK: helpers

    private func scratch(_ name: String) -> URL {
        let dir = fm.temporaryDirectory.appendingPathComponent(name, isDirectory: true)
        try? fm.removeItem(at: dir)
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    private func writePattern(_ url: URL, bytes: Int) throws {
        fm.createFile(atPath: url.path, contents: nil)
        let h = try FileHandle(forWritingTo: url)
        defer { try? h.close() }
        var chunk = Data(count: 1 << 20)
        for i in 0..<chunk.count { chunk[i] = UInt8(truncatingIfNeeded: i &* 31 &+ 7) | 1 }
        var left = bytes
        while left > 0 {
            let n = min(left, chunk.count)
            try h.write(contentsOf: n == chunk.count ? chunk : chunk.prefix(n))
            left -= n
        }
    }

    private func makePdf(pageSize: CGSize) throws -> PDFDocument {
        let data = UIGraphicsPDFRenderer(bounds: CGRect(origin: .zero, size: pageSize)).pdfData { ctx in
            ctx.beginPage()
            ("Visit https://example.com" as NSString).draw(at: CGPoint(x: 50, y: 50), withAttributes: nil)
        }
        return try XCTUnwrap(PDFDocument(data: data))
    }

    private func pngHeaderOnly(width: UInt32, height: UInt32) -> Data {
        func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
        func chunk(_ type: String, _ body: [UInt8]) -> [UInt8] {
            let t = Array(type.utf8)
            return be32(UInt32(body.count)) + t + body + be32(crc32(t + body))
        }
        let ihdr = be32(width) + be32(height) + [8, 2, 0, 0, 0]
        var out: [UInt8] = [0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]
        out += chunk("IHDR", ihdr)
        out += chunk("IEND", [])
        return Data(out)
    }

    private func crc32(_ bytes: [UInt8]) -> UInt32 {
        var c: UInt32 = 0xFFFF_FFFF
        for b in bytes {
            c ^= UInt32(b)
            for _ in 0..<8 { c = (c & 1) != 0 ? 0xEDB8_8320 ^ (c >> 1) : c >> 1 }
        }
        return c ^ 0xFFFF_FFFF
    }

    private func fillEntropy() {
        VcMobileBridge.resetEntropy()
        let sample = Data(repeating: 0x5A, count: 32)
        for _ in 0..<320 { VcMobileBridge.addEntropy(sample) }
    }

    private func waitReady() {
        let deadline = Date().addingTimeInterval(20)
        while Date() < deadline {
            if VcPortTesting.shared.ready { return }
            pump(0.1)
        }
        XCTFail("ContentView session hooks were not ready")
    }

    private func pump(_ seconds: TimeInterval) {
        RunLoop.current.run(until: Date().addingTimeInterval(seconds))
    }

    private func onMain(_ body: () -> Void) {
        if Thread.isMainThread { body() } else { DispatchQueue.main.sync(execute: body) }
    }
}
