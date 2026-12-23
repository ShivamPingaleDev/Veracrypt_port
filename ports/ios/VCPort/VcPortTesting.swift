import Foundation
import SwiftUI

extension View {
    func portTag(_ id: String) -> some View {
        accessibilityIdentifier(id)
    }
}

/// Whether Files and share sheets are skipped. Always false in Release: the
/// only switch for it is VcPortTesting, which Release does not contain (#16).
enum SystemSheets {
    #if DEBUG
    static var skipped: Bool { VcPortTesting.shared.skipSystemPickers }
    #else
    static let skipped = false
    #endif
}

/// Runs the Debug test-hook installer on appear and on a test cold start.
/// In Release it adds nothing.
struct TestHooksModifier: ViewModifier {
    let install: () -> Void
    let coldStart: () -> Void

    func body(content: Content) -> some View {
        #if DEBUG
        content
            .onAppear { install() }
            .onReceive(NotificationCenter.default.publisher(for: .vcPortTestingColdStart)) { _ in coldStart() }
        #else
        content
        #endif
    }
}

#if DEBUG
/// Hooks the UI walk and in-process tests use to skip Files and share sheets.
/// Production still presents those sheets. Debug builds only (#16): Release
/// has none of these symbols, and ports/scripts/check-release-test-hooks.sh
/// fails the release job if any come back.
extension Notification.Name {
    static let vcPortTestingColdStart = Notification.Name("dev.shivampingale.vcport.testingColdStart")
}

/// In-process session tests skip Files / share sheets the same way Android
/// instrumented tests skip SAF. Production still uses the system pickers.
final class VcPortTesting {
    static let shared = VcPortTesting()

    var skipSystemPickers = false
    var ready = false

    var status: () -> String = { "" }
    var createPassword: () -> String = { "" }
    var volumePassword: () -> String = { "" }
    var createPim: () -> String = { "" }
    var volumePim: () -> String = { "" }
    var hiddenCreatePassword: () -> String = { "" }
    var basketEmpty: () -> Bool = { true }
    var entryNames: () -> [String] = { [] }
    /// The texts the app shows for a filesystem error code (#50 #70: -12).
    var listErrorText: (Int32) -> String = { _ in "" }
    var importErrorText: (String, Int32) -> String = { _, _ in "" }
    var extractErrorText: (String, Int32) -> String = { _, _ in "" }
    var volumeInfo: () -> String? = { nil }
    var keyfileURLs: () -> [URL] = { [] }
    var containerName: () -> String = { "" }

    var selectTab: (Int) -> Void = { _ in }
    var setCreateCipher: (String) -> Void = { _ in }
    var setCreateKdf: (String) -> Void = { _ in }
    var setCreatePim: (String) -> Void = { _ in }
    var setCreateFilename: (String) -> Void = { _ in }
    var setCreateFullFormat: (Bool) -> Void = { _ in }
    var setCreateSize: (String) -> Void = { _ in }
    var setCreateHidden: (Bool) -> Void = { _ in }
    var setCreateHiddenPim: (String) -> Void = { _ in }
    var setCreateHiddenSize: (String) -> Void = { _ in }
    var setVolumePassword: (String) -> Void = { _ in }
    var setVolumePim: (String) -> Void = { _ in }
    var setProtectHidden: (Bool) -> Void = { _ in }
    var setHiddenProtectPassword: (String) -> Void = { _ in }
    var setHiddenProtectPim: (String) -> Void = { _ in }
    var setUseBackupHeader: (Bool) -> Void = { _ in }
    var setReadOnly: (Bool) -> Void = { _ in }
    var setNewPassword: (String) -> Void = { _ in }
    var setNewPim: (String) -> Void = { _ in }
    var setHeaderKdf: (String) -> Void = { _ in }
    var setKeyfileGenName: (String) -> Void = { _ in }

    var fillEntropy: () -> Void = {}
    var generateCreatePassword: () -> Void = {}
    var copyOnce: () -> Void = {}
    var generateNestedPassword: () -> Void = {}
    var copyNestedOnce: () -> Void = {}
    var generateKeyfile: () -> Void = {}
    var generateToolsKeyfile: () -> Void = {}
    var createVolume: () -> Void = {}
    var openVolume: () -> Void = {}
    var lockSession: () -> Void = {}
    var showVolumeProperties: () -> Void = {}
    var runTestVectors: () -> Void = {}
    var showMemtagStatus: () -> Void = {}
    var backupHeader: () -> Void = {}
    var changePassword: () -> Void = {}
    var setKdf: () -> Void = {}
    var applyKeyfiles: () -> Void = {}
    var removeAllKeyfiles: () -> Void = {}
    var restoreEmbedded: () -> Void = {}
    var wipeFreeSpace: () -> Void = {}
    var mkdir: (String) -> Void = { _ in }
    var addBasketFiles: ([URL]) -> Void = { _ in }
    var finishCreateSave: (URL) -> Bool = { _ in false }
    var selectContainer: (URL) -> Void = { _ in }
    var clearKeyfiles: () -> Void = {}
    var addKeyfiles: ([URL]) -> Void = { _ in }
    var importFiles: ([URL]) -> Void = { _ in }
    var exportNamed: (String, URL) -> Bool = { _, _ in false }
    var openDir: (String) -> Void = { _ in }
    var goParent: () -> Void = {}
    var goToPath: (String) -> Void = { _ in }
    var dirPath: () -> String = { "" }
    var selectedNames: () -> Set<String> = { [] }
    var transferNamed: (Set<String>, String, Bool) -> Bool = { _, _, _ in false }
    var lastTransferReport: () -> String = { "" }
    var filesAppSeesVolume: () -> Bool = { false }
    var restoreHeader: (URL) -> Void = { _ in }
    var copyHeaderBackup: (URL) -> Bool = { _ in false }
    var homeLeave: () -> Void = {}
    var selectMountSlot: (Int) -> Void = { _ in }
    var openMountedSlot: () -> Void = {}
    var selectNames: (Set<String>) -> Void = { _ in }
    var startPreview: () -> Void = {}
    var previewName: () -> String? = { nil }
    var otgDiskEnabled: () -> Bool = { false }
    var fireIdleTimeout: () -> Void = {}
    var panicWipe: () -> Void = {}
    var volumeOpen: () -> Bool = { false }
    var pickContainer: (URL) -> Void = { _ in }
    var receiveFile: (URL) -> Void = { _ in }
    var containerCachePath: () -> String? = { nil }
    var mountedCount: () -> Int = { 0 }
    var renameSelected: (String) -> Void = { _ in }
    var deleteSelected: () -> Void = {}
    var busy: () -> Bool = { false }
    var hashSelected: (String) -> Void = { _ in }
    var shareSelected: () -> Void = {}
    var lastPlainPaths: () -> [URL] = { [] }
    var pimEstimate: () -> String = { "" }
    var coldStart: () -> Void = {
        NotificationCenter.default.post(name: .vcPortTestingColdStart, object: nil)
    }
}
#endif
