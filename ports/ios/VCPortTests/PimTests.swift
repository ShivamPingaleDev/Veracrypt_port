import XCTest
@testable import VCPort

/// #59: PIM text to native value. Kotlin twin: PimTest.
final class PimTests: XCTestCase {
    func testBlankIsDefault() {
        XCTAssertEqual(Pim.value(""), 0)
        XCTAssertEqual(Pim.value("   "), 0)
        XCTAssertEqual(Pim.value("0"), 0)
    }

    func testInRangeDigitsPassThrough() {
        XCTAssertEqual(Pim.value("1"), 1)
        XCTAssertEqual(Pim.value(" 485 "), 485)
        XCTAssertEqual(Pim.value("2147468"), 2_147_468)
    }

    func testOutOfRangeIsInvalidNotDefault() {
        // Used to be Int32(text) ?? 0 -> silently the default PIM.
        XCTAssertEqual(Pim.value("2147469"), Pim.invalid)
        XCTAssertEqual(Pim.value("4294968"), Pim.invalid)
        XCTAssertEqual(Pim.value("99999999999"), Pim.invalid)
        XCTAssertEqual(Pim.value("-5"), Pim.invalid)
        XCTAssertEqual(Pim.value("+5"), Pim.invalid)
        XCTAssertEqual(Pim.value("12a"), Pim.invalid)
        XCTAssertEqual(Pim.value("١٢"), Pim.invalid)
        XCTAssertFalse(Pim.isValid("2147469"))
        XCTAssertTrue(Pim.isValid("2147468"))
    }

    func testNativeRefusesInvalidPim() {
        // The sentinel must be refused by the C core, not treated as default.
        let tmp = FileManager.default.temporaryDirectory.appendingPathComponent("pim-\(UUID().uuidString).hc")
        let rc = VcMobileBridge.createVolume(
            path: tmp.path, password: "pim-test-pw", pim: Pim.invalid, sizeBytes: 4 * 1024 * 1024,
            cipher: "AES", kdf: "HMAC-SHA-512", keyfiles: [], filesystem: "FAT")
        XCTAssertEqual(rc, -4)
        try? FileManager.default.removeItem(at: tmp)
    }
}
