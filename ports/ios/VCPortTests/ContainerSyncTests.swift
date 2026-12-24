import Foundation
import XCTest
@testable import VCPort

/// Picked containers (USB drive, Files): copy in, save back, refuse when the
/// drive is gone or the file changed. A folder in Documents stands in for the
/// drive; the simulator has no USB.
final class ContainerSyncTests: XCTestCase {
    private var drive: URL!
    private var savedLimit: Int64 = 0

    override func setUp() {
        super.setUp()
        savedLimit = ContainerSync.atomicLimit
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        drive = docs.appendingPathComponent("sync-drive", isDirectory: true)
        try? FileManager.default.removeItem(at: drive)
        try? FileManager.default.createDirectory(at: drive, withIntermediateDirectories: true)
    }

    override func tearDown() {
        ContainerSync.atomicLimit = savedLimit
        ContainerSync.deviceFlush = ContainerSync.flushDescriptor
        try? FileManager.default.removeItem(at: drive)
        super.tearDown()
    }

    private func pattern(_ size: Int, seed: UInt8) -> Data {
        Data((0..<size).map { UInt8(truncatingIfNeeded: $0 &* 31) ^ seed })
    }

    private func cacheURL() -> URL {
        FileManager.default.temporaryDirectory.appendingPathComponent("vc-in-test-\(UUID().uuidString)")
    }

    private func overwrite(_ url: URL, at offset: UInt64, with data: Data) throws {
        let handle = try FileHandle(forUpdating: url)
        try handle.seek(toOffset: offset)
        try handle.write(contentsOf: data)
        try handle.close()
    }

    func testCopyInRecordsBaselineAndUnchangedSaveWritesNothing() throws {
        let source = drive.appendingPathComponent("plain.hc")
        let original = pattern(3 * ContainerSync.chunkSize + 1234, seed: 1)
        try original.write(to: source)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }

        XCTAssertNoThrow(try ContainerSync.copyIn(picked, to: cache).get())
        XCTAssertEqual(try Data(contentsOf: cache), original)
        XCTAssertEqual(picked.baseline?.digests.count, 4)
        let before = ContainerSync.stamp(source)
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .unchanged)
        XCTAssertEqual(ContainerSync.stamp(source), before)
    }

    func testSmallContainerIsReplacedWhole() throws {
        let source = drive.appendingPathComponent("small.hc")
        try pattern(2 * ContainerSync.chunkSize, seed: 2).write(to: source)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
        _ = try ContainerSync.copyIn(picked, to: cache).get()

        try overwrite(cache, at: 300_000, with: Data(repeating: 0xAB, count: 4096))
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .replaced)
        XCTAssertEqual(try Data(contentsOf: source), try Data(contentsOf: cache))
        XCTAssertFalse(FileManager.default.fileExists(atPath: source.path + ".vcport-new"))
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .unchanged)
    }

    func testLargeContainerWritesOnlyChangedChunksInPlace() throws {
        ContainerSync.atomicLimit = 0
        let source = drive.appendingPathComponent("large.hc")
        try pattern(6 * ContainerSync.chunkSize, seed: 3).write(to: source)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
        _ = try ContainerSync.copyIn(picked, to: cache).get()

        try overwrite(cache, at: UInt64(2 * ContainerSync.chunkSize + 10), with: Data(repeating: 0x11, count: 100))
        try overwrite(cache, at: 64 * 1024, with: Data(repeating: 0x22, count: 512))
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .patched(2))
        XCTAssertEqual(try Data(contentsOf: source), try Data(contentsOf: cache))
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .unchanged)
    }

    /// A flush the drive refuses must never end in "saved".
    func testFailedFlushOfTheNewCopyLeavesTheOriginal() throws {
        let source = drive.appendingPathComponent("noflush.hc")
        let original = pattern(2 * ContainerSync.chunkSize, seed: 8)
        try original.write(to: source)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
        _ = try ContainerSync.copyIn(picked, to: cache).get()

        try overwrite(cache, at: 300_000, with: Data(repeating: 0xCD, count: 4096))
        ContainerSync.deviceFlush = { _ in false }
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .failed)
        XCTAssertEqual(try Data(contentsOf: source), original)
        XCTAssertFalse(FileManager.default.fileExists(atPath: source.path + ".vcport-new"))

        ContainerSync.deviceFlush = ContainerSync.flushDescriptor
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .replaced)
        XCTAssertEqual(try Data(contentsOf: source), try Data(contentsOf: cache))
    }

    /// In place there are three flushes: before any write, between data and
    /// headers, and at the end. Each may be the one that fails.
    func testFailedFlushInPlaceIsReportedAndSaveAgainRepairs() throws {
        ContainerSync.atomicLimit = 0
        let expected: [ContainerSync.Outcome] = [.failed, .partlyWritten, .verifyFailed]
        for (failing, outcome) in expected.enumerated() {
            let source = drive.appendingPathComponent("inplace\(failing).hc")
            let original = pattern(4 * ContainerSync.chunkSize, seed: UInt8(20 + failing))
            try original.write(to: source)
            let picked = PickedContainer(source: source)
            let cache = cacheURL()
            defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
            _ = try ContainerSync.copyIn(picked, to: cache).get()
            try overwrite(cache, at: UInt64(2 * ContainerSync.chunkSize), with: Data(repeating: 0x77, count: 64))
            try overwrite(cache, at: 100, with: Data(repeating: 0x78, count: 64))

            var flushes = 0
            ContainerSync.deviceFlush = { fd in
                defer { flushes += 1 }
                return flushes == failing ? false : ContainerSync.flushDescriptor(fd)
            }
            XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), outcome)
            let onDrive = try Data(contentsOf: source)
            if failing == 0 { XCTAssertEqual(onDrive, original) }
            if failing == 1 {
                XCTAssertEqual(onDrive.prefix(ContainerSync.chunkSize), original.prefix(ContainerSync.chunkSize), "headers stay old")
            }

            ContainerSync.deviceFlush = ContainerSync.flushDescriptor
            XCTAssertTrue(ContainerSync.save(cache: cache, to: picked).saved)
            XCTAssertEqual(try Data(contentsOf: source), try Data(contentsOf: cache))
        }
    }

    func testCopyInFailsWhenTheAppCopyCannotBeFlushed() throws {
        let source = drive.appendingPathComponent("copyin.hc")
        try pattern(ContainerSync.chunkSize, seed: 12).write(to: source)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { picked.forget() }
        ContainerSync.deviceFlush = { _ in false }
        guard case .failure(.readFailed) = ContainerSync.copyIn(picked, to: cache) else {
            return XCTFail("copy accepted without a flush")
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: cache.path))
    }

    func testFlushOfABadDescriptorFails() {
        XCTAssertFalse(ContainerSync.flushDescriptor(-1))
    }

    func testHeaderChunksAreWrittenLast() {
        let size = Int64(8 * ContainerSync.chunkSize)
        let base = (0..<8).map { Data([UInt8($0)]) }
        var now = base
        for i in [0, 3, 5, 7] { now[i] = Data([0xFF]) }
        XCTAssertEqual(ContainerSync.changedChunks(current: now, baseline: base, size: size), [3, 5, 0, 7])
        XCTAssertEqual(ContainerSync.changedChunks(current: now, baseline: [], size: size), [1, 2, 3, 4, 5, 6, 0, 7])
    }

    func testRefusesWhenTheFileChangedElsewhere() throws {
        let source = drive.appendingPathComponent("shared.hc")
        try pattern(ContainerSync.chunkSize, seed: 4).write(to: source)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
        _ = try ContainerSync.copyIn(picked, to: cache).get()

        try overwrite(cache, at: 200_000, with: Data(repeating: 0x33, count: 10))
        // Another app (or the same file on another phone) rewrote it.
        Thread.sleep(forTimeInterval: 1.1)
        let elsewhere = pattern(ContainerSync.chunkSize, seed: 9)
        try elsewhere.write(to: source)
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .changedElsewhere)
        XCTAssertEqual(try Data(contentsOf: source), elsewhere)
    }

    /// Never assume: same size and time on the drive is not enough. The
    /// chunks about to be overwritten must still hold what was copied in.
    func testInPlaceRefusesWhenTheDriveChunkChangedButTheStampDidNot() throws {
        ContainerSync.atomicLimit = 0
        let source = drive.appendingPathComponent("sneaky.hc")
        try pattern(4 * ContainerSync.chunkSize, seed: 6).write(to: source)
        // A whole-second time survives setAttributes exactly; a sub-second
        // one does not on APFS, and the stamp compares the full value.
        let when = Date(timeIntervalSince1970: 1_780_000_000)
        try FileManager.default.setAttributes([.modificationDate: when], ofItemAtPath: source.path)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
        _ = try ContainerSync.copyIn(picked, to: cache).get()
        let stamp = try XCTUnwrap(picked.baseline?.stamp)

        try overwrite(source, at: UInt64(2 * ContainerSync.chunkSize), with: Data(repeating: 0x55, count: 64))
        XCTAssertEqual(stamp.modified, when)
        try FileManager.default.setAttributes([.modificationDate: when], ofItemAtPath: source.path)
        XCTAssertEqual(ContainerSync.stamp(source), stamp)
        let onDrive = try Data(contentsOf: source)

        try overwrite(cache, at: UInt64(2 * ContainerSync.chunkSize + 100), with: Data(repeating: 0x66, count: 64))
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .changedElsewhere)
        XCTAssertEqual(try Data(contentsOf: source), onDrive)
    }

    func testCopyInChecksTheCopyItWrote() throws {
        let source = drive.appendingPathComponent("checked.hc")
        try pattern(2 * ContainerSync.chunkSize + 7, seed: 7).write(to: source)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
        _ = try ContainerSync.copyIn(picked, to: cache).get()
        XCTAssertEqual(ContainerSync.deviceDigests(cache), picked.baseline?.digests)
    }

    func testDriveMissingWritesNothingAndKeepsTheCache() throws {
        let source = drive.appendingPathComponent("unplugged.hc")
        try pattern(ContainerSync.chunkSize, seed: 5).write(to: source)
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
        _ = try ContainerSync.copyIn(picked, to: cache).get()

        try overwrite(cache, at: 1000, with: Data(repeating: 0x44, count: 10))
        let edited = try Data(contentsOf: cache)
        try FileManager.default.removeItem(at: drive)
        XCTAssertEqual(ContainerSync.save(cache: cache, to: picked), .driveMissing)
        XCTAssertEqual(try Data(contentsOf: cache), edited)
        XCTAssertFalse(MountReport.saveFailure(["unplugged.hc"], outcome: .driveMissing)!.isEmpty)
    }

    func testPartlyWrittenNeverClaimsUnchanged() {
        let line = MountReport.saveFailure(["usb.hc"], outcome: .partlyWritten) ?? ""
        XCTAssertTrue(line.hasPrefix("Not saved: usb.hc."))
        XCTAssertFalse(line.contains("Original unchanged"))
        XCTAssertEqual(MountReport.saveFailure(["usb.hc"], outcome: .failed), "Not saved: usb.hc. Original unchanged.")
        let bad = MountReport.saveFailure(["usb.hc"], outcome: .verifyFailed) ?? ""
        XCTAssertFalse(bad.contains("Original unchanged"))
    }

    func testGrantsAreBalanced() {
        let grants = ScopedGrants.shared
        grants.releaseAll()
        let held = grants.hold(drive)
        XCTAssertEqual(grants.count, held ? 1 : 0)
        grants.release(drive)
        XCTAssertEqual(grants.count, 0)
        grants.release(drive)
        XCTAssertEqual(grants.count, 0)
        _ = grants.hold(drive)
        grants.releaseAll()
        XCTAssertEqual(grants.count, 0)
    }

    private func fillEntropy() {
        VcMobileBridge.resetEntropy()
        let sample = Data(repeating: 0x5A, count: 32)
        for _ in 0..<320 {
            VcMobileBridge.addEntropy(sample)
        }
    }

    /// Issue #11: a file imported into a picked container reaches the file
    /// on the drive, and opens from there with the same password.
    func testVolumeEditReachesThePickedFile() throws {
        fillEntropy()
        let source = drive.appendingPathComponent("roundtrip.hc")
        let pw = "vcport-sync-ok"
        XCTAssertEqual(0, VcMobileBridge.createVolume(
            path: source.path, password: pw, pim: 1, sizeBytes: 2 * 1024 * 1024,
            cipher: "AES", kdf: "HMAC-SHA-512", keyfiles: []
        ))
        let picked = PickedContainer(source: source)
        let cache = cacheURL()
        defer { try? FileManager.default.removeItem(at: cache); picked.forget() }
        _ = try ContainerSync.copyIn(picked, to: cache).get()

        var err: Int32 = 0
        guard let handle = VcMobileBridge.open(path: cache.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
            return XCTFail("open cache: \(err)")
        }
        let note = drive.appendingPathComponent("NOTE.TXT")
        try Data("reached-the-drive\n".utf8).write(to: note)
        XCTAssertEqual(0, VcMobileBridge.importFile(handle, destDir: "/", src: note.path, destName: "NOTE.TXT"))
        VcMobileBridge.close(handle)
        XCTAssertTrue(ContainerSync.save(cache: cache, to: picked).saved)

        guard let reopened = VcMobileBridge.open(path: source.path, password: pw, pim: 1, keyfiles: [], error: &err) else {
            return XCTFail("open source: \(err)")
        }
        defer { VcMobileBridge.close(reopened) }
        guard case .success(let listed) = VcMobileBridge.listDir(reopened, path: "/") else {
            return XCTFail("list")
        }
        XCTAssertTrue(listed.contains { $0.name == "NOTE.TXT" })
    }
}
