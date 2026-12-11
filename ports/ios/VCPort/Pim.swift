import Foundation

/// PIM field text to the value the native layer gets (#59).
///
/// Desktop VeraCrypt caps the PIM at 2,147,468 so 15000 + PIM x 1000 fits a
/// signed 32-bit int. A blank field is the default (0). Anything else that is
/// not plain digits in 0...max becomes `invalid`: the native call refuses it
/// with VC_ERR_ARGUMENT. It used to become 0 (`Int32(text) ?? 0`), so a
/// mistyped or too-long PIM silently created or opened with the default.
enum Pim {
    static let max: Int32 = 2_147_468
    static let invalid: Int32 = -1
    static let rangeMessage = "PIM must be a whole number from 0 to 2147468 (0 = default)."

    static func value(_ text: String) -> Int32 {
        let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if t.isEmpty { return 0 }
        guard t.count <= 7, t.unicodeScalars.allSatisfy({ $0.value >= 48 && $0.value <= 57 }),
              let v = Int32(t), v <= max else { return invalid }
        return v
    }

    static func isValid(_ text: String) -> Bool { value(text) != invalid }
}
