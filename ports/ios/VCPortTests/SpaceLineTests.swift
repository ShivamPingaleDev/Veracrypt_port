import XCTest
@testable import VCPort

/// Free space line. Kotlin twin: SpaceLineTest.
final class SpaceLineTests: XCTestCase {
    private let mib: UInt64 = 1 << 20
    private let gib: UInt64 = 1 << 30

    func testRoundsDownSoItNeverPromisesRoomThatIsNotThere() {
        XCTAssertEqual(SizeUnit.spaceLine(free: 2 * gib - 1, total: 2 * gib), "1.99 GiB free of 2.00 GiB")
        XCTAssertEqual(SizeUnit.spaceLine(free: gib + gib / 20 + 1, total: 64 * gib), "1.05 GiB free of 64.00 GiB")
        XCTAssertEqual(SizeUnit.spaceLine(free: gib - 1, total: gib), "1023 MiB free of 1.00 GiB")
        XCTAssertEqual(SizeUnit.spaceLine(free: 10 * mib - 1, total: 10 * mib), "9 MiB free of 10 MiB")
    }

    func testFullVolume() {
        XCTAssertEqual(SizeUnit.spaceLine(free: 0, total: 2 * mib), "0 KiB free of 2 MiB")
        XCTAssertEqual(SizeUnit.spaceLine(free: 1023, total: 2 * mib), "0 KiB free of 2 MiB")
    }
}
