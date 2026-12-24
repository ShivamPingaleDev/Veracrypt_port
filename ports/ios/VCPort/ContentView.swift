import SwiftUI
import UniformTypeIdentifiers
import CryptoKit
import UIKit

/// Eight slots, this process only. Not a system drive.
let mountSlots = 8

/// One open container in this process. The handle points at the cache copy.
struct MountedVolume: Identifiable {
    let id = UUID()
    let handle: OpaquePointer
    let sourceURL: URL
    let url: URL
    let label: String
    var dirPath: String
    var entries: [VaultEntry]
    var truncated: Bool
    var readOnly: Bool = false
    /// Free space line for the Mounted tab. Empty when it could not be counted.
    var space: String = ""
    /// The file picked in Files (USB drive, iCloud, On My iPhone) that this
    /// cache copy saves back to. Nil for app-owned files.
    var picked: PickedContainer? = nil
    /// Last save back to the picked file failed. Cleared by a later save.
    var unsaved: Bool = false
    var unsavedNote: String = ""
    /// Dismount was tapped once and the save failed; the next tap drops it.
    var dismountRefused: Bool = false
}

/// iOS session. The picked file is copied into app cache before native open.
/// Home and the lock screen save mounted containers, then close them. Panic
/// closes and does not write the cache file back.
struct ContentView: View {
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.horizontalSizeClass) private var horizontalSizeClass
    @State var containerURL: URL?
    /// The picked file behind containerURL when containerURL is its app copy.
    @State var pickedContainer: PickedContainer?
    @State var pendingCreateURL: URL?
    @State var password = ""
    @State var lastUnlockPassword = ""
    @State var lastUnlockPim = "0"
    /// #64: the container the remembered secret unlocked (its source path).
    @State var lastUnlockKey = ""
    @State var pim = "0"
    @State var useTextPassword = true
    @State var keyfileURLs: [URL] = []
    @State var headerKeyfileURLs: [URL] = []
    @State var keyfileGenName = "keyfile.bin"
    @State var keyfileGenCount = "1"
    @State var keyfileImporterPresented = false
    @State var status = "Offline. Choose a VeraCrypt container, or share an encrypted file as-is."
    @State var entries: [VaultEntry] = []
    @State var importerPresented = false
    @State var shareEncImporterPresented = false
    @State var volumeHandle: OpaquePointer?
    @State var mountedVolumes: [MountedVolume] = []
    @State var activeMountIndex = 0
    @State var showOpenAnother = false
    @State var pimEstimateResult = ""
    @State var hashResult = ""
    @State var transferMove: Bool? = nil
    @State var dirPath = ""
    @State var listTruncated = false
    @State var incomingFile: URL?
    @State var lastPlain: [URL] = []
    @State var selectedNames: Set<String> = []
    @State var previewItem: InAppPreviewItem?
    @State var createCipher = VcMobileBridge.defaultCipher
    @State var createKdf = VcMobileBridge.defaultKdf
    @State var createSizeAmount = "16"
    @State var createSizeUnit = SizeUnit.mib
    @State var createFilesystem = "FAT"
    @State var createHiddenSizeAmount = "4"
    @State var createHiddenSizeUnit = SizeUnit.mib
    @State var createPassword = ""
    @State var createPim = "0"
    @State var createHidden = false
    @State var createHiddenPassword = ""
    @State var createHiddenPim = "0"
    @State var createFileName = "volume.hc"
    @State var createFullFormat = false
    @State var entropyPercent = 0
    @State var newPassword = ""
    @State var newPim = "0"
    @State var headerKdf = "(keep current)"
    @State var useBackupHeader = false
    @State var readOnlyOpen = false
    @State var trueCryptMode = false
    @State var protectHidden = false
    @State var hiddenProtectPassword = ""
    @State var hiddenProtectPim = "0"
    @State var newFolderPresented = false
    @State var renamePresented = false
    @State var namePromptValue = ""
    @State var restoreHeaderPresented = false
    @State var copyFromDevicePresented = false
    @State var moveFromDevice = false
    @State var busy = false
    /// #13: Home / app switcher while work runs. The leave is queued, not
    /// skipped: endWork runs it if the app is still in the background.
    @State var leaveDeferred = false
    @State var leaveTask: UIBackgroundTaskIdentifier = .invalid
    @State var workTitle = ""
    @State var workPercent = -1
    @State var transferQueue = TransferQueue()
    @State var transferJobs: [TransferJob] = []
    @State var transferEta = ""
    @State var lastTransferReport = ""
    @State var entropyMarks: [CGPoint] = []
    @State var holdLock = false
    @State var basketURLs: [URL] = []
    @State var basketHashes: [String: String] = [:]
    @State var basketImporterPresented = false
    @State var hiddenKeyfileURLs: [URL] = []
    @State var hiddenKeyfileImporterPresented = false

    @State var selectedTab = 0
    @State var sessionResetPulse = 0
    @State var sessionResetFlash = false
    @AppStorage("vc_port_idle_minutes") var idleMinutes = 0
    @State var idleAmountText = "0"
    @State var idleUnit = IdleUnit.minutes
    @State var idleTask: Task<Void, Never>?

    var selectableFileNames: Set<String> {
        Set(entries.filter { !$0.isDir }.map(\.name))
    }

    var holdingForPicker: Bool {
        holdLock || importerPresented
            || shareEncImporterPresented || keyfileImporterPresented
            || restoreHeaderPresented || copyFromDevicePresented || basketImporterPresented
            || hiddenKeyfileImporterPresented
    }

    var body: some View {
        ZStack {
            NavigationStack {
                sessionRoot
            }
            .animation(.easeOut(duration: 0.15), value: busy)
            if busy {
                WorkOverlay(
                    title: workTitle.isEmpty ? status : workTitle,
                    percent: workPercent,
                    jobs: transferJobs,
                    eta: transferEta,
                    onCancel: { transferQueue.requestCancel() }
                )
                    .transition(.opacity)
            }
            if scenePhase != .active {
                // iOS saves an app-switcher snapshot to disk. Cover file names first.
                PrivacyCover()
            }
        }
        .task(id: busy) {
            guard busy else { return }
            while !Task.isCancelled {
                workPercent = VcMobileBridge.progressPercent()
                let phase = VcMobileBridge.progressPhase()
                if !phase.isEmpty {
                    workTitle = phase
                }
                try? await Task.sleep(nanoseconds: 100_000_000)
            }
        }
        .modifier(TestHooksModifier(install: installTestingHooksIfDebug, coldStart: {
            resetLaunchState()
            installTestingHooksIfDebug()
        }))
    }

    /// Debug: wires the test controls. Release: nothing (#16).
    func installTestingHooksIfDebug() {
        #if DEBUG
        installTestingHooks()
        #endif
    }

    var sessionTabs: some View {
        TabView(selection: $selectedTab) {
            volumeTab
                .tag(0)
                .tabItem { Label("Volume", systemImage: "lock") }
                .portTag("tab_volume")
            createTab
                .tag(1)
                .tabItem { Label("Create", systemImage: "plus.rectangle.on.folder") }
                .portTag("tab_create")
            mountedVolumeForm
                .tag(2)
                .tabItem { Label("Mounted", systemImage: "externaldrive") }
                .portTag("tab_mounted")
            toolsTab
                .tag(3)
                .tabItem { Label("Tools", systemImage: "wrench.and.screwdriver") }
                .portTag("tab_tools")
        }
        .frame(maxWidth: horizontalSizeClass == .regular ? 760 : .infinity)
        .frame(maxWidth: .infinity)
    }

    var sessionChrome: some View {
        sessionTabs
            .disabled(busy)
            .navigationTitle("VC Port \(SourcePin.localVersion)")
            .tint(Color(red: 10 / 255, green: 108 / 255, blue: 206 / 255))
            .toolbarBackground(Color(red: 10 / 255, green: 108 / 255, blue: 206 / 255), for: .navigationBar)
            .toolbarBackground(.visible, for: .navigationBar)
            .toolbarColorScheme(.dark, for: .navigationBar)
            .toolbar {
                if volumeHandle != nil {
                    ToolbarItem(placement: .navigationBarLeading) {
                        Button("Dismount") { lockSession() }
                    }
                }
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Panic wipe", role: .destructive) { panicWipe() }
                }
            }
    }

    var sessionPickers: some View {
        sessionChrome
            .fileImporter(isPresented: $importerPresented, allowedContentTypes: [.item, .data]) { result in
                switch result {
                case .success(let url):
                    ingestPickedContainer(url)
                case .failure:
                    holdLock = false
                }
            }
            .fileImporter(
                isPresented: $shareEncImporterPresented,
                allowedContentTypes: [.item, .data],
                allowsMultipleSelection: true
            ) { result in
                if case .success(let urls) = result {
                    urls.forEach { _ = ScopedGrants.shared.hold($0) }
                    if urls.isEmpty { return }
                    status = "Sharing \(urls.count) encrypted file(s) as-is."
                    SystemShare.present(items: urls)
                }
            }
            .fileImporter(
                isPresented: $keyfileImporterPresented,
                allowedContentTypes: [.data],
                allowsMultipleSelection: true
            ) { result in
                holdLock = false
                if case .success(let urls) = result {
                    urls.forEach { _ = ScopedGrants.shared.hold($0) }
                    var skipped: [String] = []
                    for url in urls {
                        if alreadyHasKeyfile(url, in: keyfileURLs) {
                            skipped.append(url.lastPathComponent)
                        } else {
                            keyfileURLs.append(url)
                        }
                    }
                    if !skipped.isEmpty {
                        status = "Already in this session: \(skipped.joined(separator: ", ")). Remove it first. VeraCrypt mixes every listed keyfile — the same file twice is a different mix."
                    }
                }
            }
            .fileImporter(isPresented: $restoreHeaderPresented, allowedContentTypes: [.data]) { result in
                if case .success(let url) = result {
                    let held = ScopedGrants.shared.hold(url)
                    restoreVolumeHeader(url)
                    if held { ScopedGrants.shared.release(url) }
                }
            }
            .fileImporter(
                isPresented: $basketImporterPresented,
                allowedContentTypes: [.item, .data],
                allowsMultipleSelection: true
            ) { result in
                holdLock = false
                if case .success(let urls) = result {
                    urls.forEach { _ = ScopedGrants.shared.hold($0) }
                    for url in urls where !basketURLs.contains(url) {
                        basketURLs.append(url)
                    }
                    status = "Basket: \(basketSummary(basketURLs)). SHA-256 runs in this session only."
                    DispatchQueue.global(qos: .utility).async {
                        var extra: [String: String] = [:]
                        for url in urls {
                            if let hex = sha256File(url) {
                                extra[url.path] = hex
                            }
                        }
                        DispatchQueue.main.async {
                            basketHashes.merge(extra) { _, new in new }
                        }
                    }
                }
            }
            .fileImporter(
                isPresented: $hiddenKeyfileImporterPresented,
                allowedContentTypes: [.item, .data],
                allowsMultipleSelection: true
            ) { result in
                holdLock = false
                if case .success(let urls) = result {
                    urls.forEach { _ = ScopedGrants.shared.hold($0) }
                    var skipped: [String] = []
                    for url in urls {
                        if alreadyHasKeyfile(url, in: hiddenKeyfileURLs) {
                            skipped.append(url.lastPathComponent)
                        } else {
                            hiddenKeyfileURLs.append(url)
                        }
                    }
                    status = skipped.isEmpty
                        ? "Nested keyfile(s) added. First 1 MiB, same as VeraCrypt."
                        : "Already in this session: \(skipped.joined(separator: ", ")). Remove it first. VeraCrypt mixes every listed keyfile — the same file twice is a different mix."
                }
            }
            .fileImporter(
                isPresented: $copyFromDevicePresented,
                allowedContentTypes: [.item, .data],
                allowsMultipleSelection: true
            ) { result in
                if case .success(let urls) = result {
                    urls.forEach { _ = ScopedGrants.shared.hold($0) }
                    importFromDevice(urls, move: moveFromDevice)
                }
            }
    }

    var sessionDialogs: some View {
        sessionPickers
            .alert("New folder", isPresented: $newFolderPresented) {
                TextField("Name", text: $namePromptValue)
                    .portTag("name_prompt")
                Button("Create") { mkdirInVolume(namePromptValue) }
                    .portTag("name_prompt_ok")
                Button("Cancel", role: .cancel) {}
            }
            .alert("Rename", isPresented: $renamePresented) {
                TextField("Name", text: $namePromptValue)
                Button("Rename") { renameSelected(namePromptValue) }
                Button("Cancel", role: .cancel) {}
            }
            .confirmationDialog(
                transferMove == true ? "Move to volume" : "Copy to volume",
                isPresented: Binding(
                    get: { transferMove != nil },
                    set: { if !$0 { transferMove = nil } }
                )
            ) {
                ForEach(Array(mountedVolumes.enumerated().filter { $0.offset != activeMountIndex }), id: \.element.id) { _, dest in
                    Button(dest.label) {
                        let move = transferMove == true
                        transferMove = nil
                        let files = entries.filter { selectedNames.contains($0.name) && !$0.isDir }
                        guard !files.isEmpty else {
                            status = "Tap one or more files, then Copy to volume or Move to volume."
                            return
                        }
                        transferBetweenVolumes(entries: files, dest: dest, move: move)
                    }
                }
                Button("Cancel", role: .cancel) { transferMove = nil }
            } message: {
                Text("Selected files land in the folder last opened on that volume.")
            }
            .sheet(isPresented: $showOpenAnother) {
                NavigationStack {
                    Form {
                        openVolumeForm(mountedSlot: true)
                    }
                    .navigationTitle("Open volume")
                    .toolbar {
                        ToolbarItem(placement: .cancellationAction) {
                            Button("Cancel") { showOpenAnother = false }
                                .portTag("mounted_open_cancel")
                        }
                    }
                }
                .portTag("mounted_open_dialog")
            }
            .sheet(item: $previewItem) { item in
                InAppPreviewSheet(item: item) {
                    previewItem = nil
                    InAppPreview.wipe()
                }
            }
    }

    var sessionRoot: some View {
        sessionDialogs
            .onChange(of: scenePhase) { phase in
                if phase != .active && previewItem != nil {
                    // #20: the app-switcher snapshot can be taken while the
                    // scene is only inactive, and a sheet sits above the
                    // in-view PrivacyCover. Drop the plaintext preview now;
                    // PrivacyShield covers the whole window, sheets included.
                    previewItem = nil
                    InAppPreview.wipe()
                }
                if phase == .background && !holdingForPicker {
                    if busy {
                        deferLeaveUntilWorkEnds()
                    } else {
                        dismountOnLeave()
                    }
                }
                if phase == .active {
                    cancelDeferredLeave()
                    bumpIdle()
                }
            }
            .onReceive(NotificationCenter.default.publisher(for: UIApplication.protectedDataWillBecomeUnavailableNotification)) { _ in
                if volumeHandle != nil {
                    closeOpenVolumes("Screen locked. Volume closed.")
                }
            }
            .simultaneousGesture(
                DragGesture(minimumDistance: 0).onChanged { _ in bumpIdle() }
            )
            .onChange(of: basketURLs) { _ in syncCreateSizeFromBasket() }
            .onChange(of: createHidden) { _ in syncCreateSizeFromBasket() }
            .onChange(of: createHiddenSizeAmount) { _ in syncCreateSizeFromBasket() }
            .onChange(of: createHiddenSizeUnit) { _ in syncCreateSizeFromBasket() }
            .onAppear {
                let split = SessionIdle.split(idleMinutes)
                idleAmountText = String(split.amount)
                idleUnit = split.unit
            }
            .onOpenURL { url in
                // Issue #42: copy into app storage like Choose container, and
                // save back to the caller's file only on a verified save.
                ingestPickedContainer(
                    url,
                    selectedStatus: "Received \(url.lastPathComponent). Any extension can be a volume. Open with the correct password, PIM, and keyfiles."
                )
                incomingFile = url
            }
    }

    @ViewBuilder
    var statusSection: some View {
        Section("Status") {
            HStack(alignment: .top, spacing: 10) {
                Capsule()
                    .fill(statusTone)
                    .frame(width: 4, height: 36)
                Text(status)
                    .portTag("status")
                    .accessibilityValue(status)
            }
            .padding(.vertical, 4)
            .padding(.horizontal, 6)
            .background(
                RoundedRectangle(cornerRadius: 8)
                    .fill(sessionResetFlash ? Color(red: 0.15, green: 0.48, blue: 0.25).opacity(0.18) : Color.clear)
            )
            .portTag("session_reset_banner")
            .animation(.easeInOut(duration: 0.35), value: sessionResetFlash)
        }
    }

    @ViewBuilder
    var incomingSection: some View {
        if let incoming = incomingFile {
            Section("Received from another app") {
                Text(incoming.lastPathComponent)
                Button("Open as container") {
                    // Issue #42: never mount the caller's file in place.
                    if activePicked?.source != incoming || containerURL == nil {
                        ingestPickedContainer(incoming)
                        incomingFile = incoming
                    }
                    selectedTab = 0
                }
                Button("Share encrypted file") {
                    SystemShare.present(items: [incoming])
                }
            }
        }
    }

    @ViewBuilder
    var inFrontSection: some View {
        Section("In front of you") {
            Text(inFrontLabel)
                .font(.caption)
            Button("Share encrypted") { shareInFrontEncrypted() }
            Button("Share decrypted") { shareInFrontDecrypted() }
                .disabled(!canShareDecrypted)
        }
    }

    @ViewBuilder
    var keyfileRows: some View {
        Text("Pick several files. Any extension. VeraCrypt mixes the first 1 MiB of each.")
            .font(.caption)
            .foregroundStyle(.secondary)
        ForEach(keyfileURLs, id: \.self) { url in
            HStack {
                Text(url.lastPathComponent)
                Spacer()
                Button("Remove") {
                    keyfileURLs.removeAll { $0 == url }
                    ScopedGrants.shared.release(url)
                }
            }
        }
        Button("Add keyfiles…") {
            holdLock = true
            keyfileImporterPresented = true
        }
        .portTag("add_keyfiles")
        TextField("Keyfile name (any extension)", text: $keyfileGenName)
            .portTag("create_keyfile_name")
        TextField("How many (1–8)", text: $keyfileGenCount)
            .keyboardType(.numberPad)
            .portTag("create_keyfile_count")
        Button("Generate keyfile and add") { generateKeyfile(nested: false) }
            .portTag("create_generate_keyfile")
    }

    var inFrontLabel: String {
        let selected = entries.filter { selectedNames.contains($0.name) && !$0.isDir }
        if !selected.isEmpty {
            return selected.map(\.name).joined(separator: ", ") + " — decrypted from the open volume"
        }
        if let live = lastPlain.first, FileManager.default.fileExists(atPath: live.path) {
            return live.lastPathComponent + " — decrypted copy"
        }
        if let containerName {
            return "\(containerName) — encrypted file in front"
        }
        if let incoming = incomingFile {
            return "\(incoming.lastPathComponent) — encrypted file in front"
        }
        return "Nothing in front. Select a container or file, then share from here."
    }

    var canShareDecrypted: Bool {
        entries.contains { selectedNames.contains($0.name) && !$0.isDir }
            || lastPlain.contains { FileManager.default.fileExists(atPath: $0.path) }
    }

    var statusTone: Color {
        let lower = status.lowercased()
        if ["fail", "could not", "wrong", "empty"].contains(where: { lower.contains($0) }) {
            return .red
        }
        if ["opened", "copied", "created", "moved", "wiped", "complete", "saved", "renamed", "deleted", "session cleared", "dismounted"].contains(where: { lower.contains($0) }) {
            return Color(red: 0.15, green: 0.48, blue: 0.25)
        }
        return Color(red: 10 / 255, green: 108 / 255, blue: 206 / 255)
    }

    func collectCreateEntropy(_ value: DragGesture.Value) {
        var bytes = [UInt8](repeating: 0, count: 24)
        func put(_ offset: Int, _ v: UInt32) {
            bytes[offset] = UInt8(v & 0xff)
            bytes[offset + 1] = UInt8((v >> 8) & 0xff)
            bytes[offset + 2] = UInt8((v >> 16) & 0xff)
            bytes[offset + 3] = UInt8((v >> 24) & 0xff)
        }
        put(0, Float(value.location.x).bitPattern)
        put(4, Float(value.location.y).bitPattern)
        let t = DispatchTime.now().uptimeNanoseconds
        put(8, UInt32(truncatingIfNeeded: t))
        put(12, UInt32(truncatingIfNeeded: t >> 32))
        put(16, Float(value.translation.width).bitPattern)
        put(20, Float(value.translation.height).bitPattern)
        entropyMarks.append(value.location)
        if entropyMarks.count > 96 {
            entropyMarks.removeFirst(entropyMarks.count - 96)
        }
        VcMobileBridge.addEntropy(Data(bytes))
        entropyPercent = Int(VcMobileBridge.entropyPercent())
    }

    /// Files.app only sees a volume through a File Provider extension. This app has none.
    func mountedVolumeAppearsInFilesApp() -> Bool {
        guard let plugIns = Bundle.main.builtInPlugInsURL else { return false }
        let items = (try? FileManager.default.contentsOfDirectory(at: plugIns, includingPropertiesForKeys: nil)) ?? []
        return items.contains { $0.lastPathComponent.localizedCaseInsensitiveContains("FileProvider") }
    }

    func publishTransferQueue() {
        let gen = transferQueue.generation
        let jobs = transferQueue.snapshot()
        let eta = transferQueue.etaLabel()
        let apply = {
            if gen != self.transferQueue.generation { return }
            self.transferJobs = jobs
            self.transferEta = eta
        }
        if Thread.isMainThread {
            apply()
        } else {
            DispatchQueue.main.async(execute: apply)
        }
    }

    func clearTransferQueue() {
        let jobs = transferQueue.snapshot()
        if !jobs.isEmpty {
            lastTransferReport = jobs.map { "\($0.name)=\($0.state.label)" }.joined(separator: "\n")
        }
        transferQueue.reset()
        transferJobs = []
        transferEta = ""
    }

    func beginWork(_ title: String, updateStatus: Bool = true) {
        VcMobileBridge.resetProgress()
        workTitle = title
        workPercent = -1
        busy = true
        if updateStatus {
            status = title
        }
    }

    func endWork() {
        busy = false
        workTitle = ""
        workPercent = -1
        VcMobileBridge.resetProgress()
        if leaveDeferred {
            DispatchQueue.main.async { runDeferredLeave() }
        }
    }

    /// Ask iOS for time so the running work can finish, then close. If the
    /// time runs out first, close anyway: running copies are cancelled at the
    /// next cluster and the native layer waits for them (vc_close).
    func deferLeaveUntilWorkEnds() {
        leaveDeferred = true
        guard leaveTask == .invalid else { return }
        leaveTask = UIApplication.shared.beginBackgroundTask(withName: "vcport-leave") {
            DispatchQueue.main.async {
                if leaveDeferred {
                    leaveDeferred = false
                    dismountOnLeave()
                }
                endLeaveTask()
            }
        }
    }

    func runDeferredLeave() {
        guard leaveDeferred, !busy else { return }
        leaveDeferred = false
        if UIApplication.shared.applicationState == .background && !holdingForPicker {
            dismountOnLeave()
        }
        endLeaveTask()
    }

    func cancelDeferredLeave() {
        leaveDeferred = false
        endLeaveTask()
    }

    private func endLeaveTask() {
        if leaveTask != .invalid {
            UIApplication.shared.endBackgroundTask(leaveTask)
            leaveTask = .invalid
        }
    }

    func shareInFrontEncrypted() {
        if let incoming = incomingFile {
            status = "Sharing \(incoming.lastPathComponent) encrypted as-is."
            SystemShare.present(items: [incoming])
            return
        }
        if let file = containerFileToShare {
            status = "Sharing encrypted file as-is."
            SystemShare.present(items: [file])
            return
        }
        shareEncImporterPresented = true
    }

    func shareInFrontDecrypted() {
        let selected = entries.filter { selectedNames.contains($0.name) && !$0.isDir }
        if volumeHandle != nil, !selected.isEmpty {
            shareVaultFiles(selected)
            return
        }
        if let live = lastPlain.first, FileManager.default.fileExists(atPath: live.path) {
            status = "Sharing decrypted \(live.lastPathComponent)."
            SystemShare.present(items: lastPlain.filter { FileManager.default.fileExists(atPath: $0.path) })
            return
        }
        status = "Tap files in an open volume, then Share decrypted."
    }

    func createVolume() {
        if createPassword.isEmpty && keyfileURLs.isEmpty {
            status = "Type a volume password, or add a keyfile."
            return
        }
        if !createPassword.isEmpty && createPassword.count < 16 && keyfileURLs.isEmpty {
            status = "Use Generate strong password, or type at least 16 characters. Nothing is saved."
            return
        }
        if entropyPercent < 100 {
            status = "Move your finger in the blank area until the randomness bar is full."
            return
        }
        var hiddenBytes: UInt64 = 0
        if createHidden {
            if createHiddenPassword.isEmpty && hiddenKeyfileURLs.isEmpty {
                status = "Nested volume needs a password or keyfile, different from the outer volume."
                return
            }
            if !createHiddenPassword.isEmpty && createHiddenPassword.count < 16 && hiddenKeyfileURLs.isEmpty {
                status = "Nested volume password must be at least 16 characters, and different from the outer password."
                return
            }
            guard createHiddenPassword != createPassword || createHiddenPassword.isEmpty else {
                status = "Use a different password for the nested volume."
                return
            }
            guard let nested = parseSizeBytes(amount: createHiddenSizeAmount, unit: createHiddenSizeUnit),
                  nested >= SizeUnit.minVolume else {
                status = "Nested size must be at least 2 MiB and less than half the outer size, so the outer volume has room."
                return
            }
            hiddenBytes = nested
        }
        let asked = parseSizeBytes(amount: createSizeAmount, unit: createSizeUnit) ?? 0
        if basketURLs.isEmpty {
            guard asked >= SizeUnit.minVolume, asked <= SizeUnit.maxVolume else {
                status = "Size must be 2 MiB–64 GiB (KiB, MiB, or GiB)."
                return
            }
        }
        let bytes = volumeBytesForBasket(asked: asked, urls: basketURLs, hiddenBytes: hiddenBytes)
        if bytes > SizeUnit.maxVolume {
            status = "Basket is too large for a 64 GiB phone volume. Remove files."
            return
        }
        if let shortage = AppStorageSpace.shortageMessage(payload: bytes) {
            status = shortage
            return
        }
        if createHidden {
            guard bytes >= SizeUnit.minVolume * 4, hiddenBytes * 2 < bytes else {
                status = "Nested size must be at least 2 MiB and less than half the outer size, so the outer volume has room."
                return
            }
        }
        startCreateVolume(sizeBytes: bytes, hiddenBytes: hiddenBytes)
    }

    func startCreateVolume(sizeBytes: UInt64, hiddenBytes: UInt64) {
        let dest = FileManager.default.temporaryDirectory.appendingPathComponent(Self.sanitizeDisguiseName(createFileName))
        beginWork("Creating \(SizeUnit.formatBytes(sizeBytes)) \(createCipher) / \(createKdf) volume…")
        let password = createPassword
        let pim = Pim.value(createPim)
        let cipher = createCipher
        let kdf = createKdf
        let keys = keyfileURLs.map(\.path)
        let hiddenPw = createHidden ? createHiddenPassword : ""
        let hiddenPimVal = Pim.value(createHiddenPim)
        let nested = createHidden
        let basket = basketURLs
        let hashes = basketHashes
        let hiddenKeys = hiddenKeyfileURLs.map(\.path)
        var filesystem = createFilesystem
        if sizeBytes >= 4 * 1024 * 1024 * 1024 { filesystem = "exFAT" }
        let fullFormat = createFullFormat || createHidden
        DispatchQueue.global(qos: .userInitiated).async {
            let rc = VcMobileBridge.createVolume(
                path: dest.path,
                password: password,
                pim: pim,
                sizeBytes: sizeBytes,
                cipher: cipher,
                kdf: kdf,
                keyfiles: keys,
                hiddenPassword: hiddenPw,
                hiddenPim: hiddenPimVal,
                hiddenSizeBytes: hiddenBytes,
                hiddenKeyfiles: hiddenKeys,
                filesystem: filesystem,
                fullFormat: fullFormat
            )
            var packed = 0
            var packFail: String?
            if rc == 0 && !basket.isEmpty {
                var error: Int32 = 0
                if let handle = VcMobileBridge.open(
                    path: dest.path,
                    password: password,
                    pim: pim,
                    keyfiles: keys,
                    error: &error
                ) {
                    var used = Set<String>()
                    for url in basket {
                        if let err = importURLIntoVolume(handle, url, used: &used) {
                            packFail = err
                            break
                        }
                        packed += 1
                    }
                    writeBasketProof(handle, urls: basket, hashes: hashes)
                    VcMobileBridge.close(handle)
                } else {
                    packFail = "Created the volume, but could not open it to copy the basket."
                }
            }
            DispatchQueue.main.async {
                endWork()
                if rc != 0 {
                    let discarded = FileManager.default.fileExists(atPath: dest.path)
                    if discarded { wipeFile(dest) }
                    status = createErrorMessage(rc) + (discarded ? " The incomplete file was discarded. (code -9)" : "")
                    return
                }
                entropyPercent = 0
                entropyMarks = []
                VcMobileBridge.resetEntropy()
                pendingCreateURL = dest
                var msg = "Created \(SizeUnit.formatBytes(sizeBytes)) \(cipher) / \(kdf) \(filesystem) volume as \(dest.lastPathComponent) (standard VeraCrypt file; the name is only a disguise). Open volume, or Share encrypted. Same password, PIM, and keyfiles open it on a PC, Mac, or another phone — the extension is ignored."
                if packed > 0 {
                    msg += " Copied \(packed) file(s) from the basket into the volume. SHA-256 proof is BASKET.sha256 inside the volume."
                    if packFail == nil {
                        basketURLs = []
                        basketHashes = [:]
                    }
                }
                if let packFail {
                    msg += " \(packFail)"
                }
                if nested {
                    msg += " Nested volume is inside; open it with the nested password. Do not fill the outer volume."
                }
                status = msg
                holdLock = true
                SystemFiles.exportCopy(url: dest) { saved in
                    holdLock = false
                    incomingFile = nil
                    if let saved {
                        wipeCreateSecrets(
                            statusMessage: "Saved \(saved.lastPathComponent). Session cleared. Choose a volume, then Open."
                        )
                    } else {
                        discardPendingCreate()
                    }
                }
            }
        }
    }

    func ingestPickedContainer(_ url: URL, selectedStatus: String? = nil) {
        incomingFile = nil
        holdLock = false
        replacePickedContainer(nil)
        if isTemporaryContainer(url), FileManager.default.isReadableFile(atPath: url.path) {
            containerURL = url
            status = selectedStatus ?? "Selected \(url.lastPathComponent)"
            return
        }
        // Keep the picked file and its app copy apart for the life of the
        // mount, so saves go back to the drive (issue #11).
        let picked = PickedContainer(source: url)
        replacePickedContainer(picked)
        containerURL = nil
        copyPickedIntoCache(picked, selectedStatus: selectedStatus)
    }

    func ensureContainerURL() -> URL? {
        if let url = containerURL, InPlaceContainer.usable(url) {
            return url
        }
        // A picked file is copied again by copyPickedIntoCache, off the main queue.
        if activePicked != nil { return nil }
        guard let url = containerURL, let copied = copyScopedFile(url),
              FileManager.default.isReadableFile(atPath: copied.path) else {
            return nil
        }
        containerURL = copied
        return copied
    }

    func openVolume() {
        guard containerURL?.path != nil else {
            status = "Select a container first."
            return
        }
        let text = useTextPassword ? password : ""
        if text.isEmpty && keyfileURLs.isEmpty {
            status = "Type the volume password, or add a keyfile."
            return
        }
        startOpenVolume()
    }

    func startOpenVolume() {
        if let picked = activePicked, InPlaceContainer.isInPlace(containerURL) {
            if mountedVolumes.contains(where: { $0.picked === picked }) {
                status = "That container is already mounted. Switch to it on the Mounted tab."
                return
            }
            if !readOnlyOpen, !tooBigToCopy(picked) {
                // Chosen with Read-only ticked and unticked since: changes need the copy.
                copyPickedIntoCache(picked) { startOpenVolume() }
                return
            }
        }
        if let picked = activePicked, containerURL.map({ !InPlaceContainer.usable($0) }) ?? true {
            // The app copy was saved back and wiped at the last dismount.
            copyPickedIntoCache(picked) { startOpenVolume() }
            return
        }
        guard let sourceURL = containerURL else {
            status = AppStorageSpace.lastError.isEmpty
                ? "Could not read the container file. Pick it again from Files."
                : AppStorageSpace.lastError
            return
        }
        let picked = activePicked
        guard let url = ensureContainerURL() else {
            status = AppStorageSpace.lastError.isEmpty
                ? "Could not read the container file. Pick it again from Files."
                : AppStorageSpace.lastError
            return
        }
        let path = url.path
        let text = useTextPassword ? password : ""
        if text.isEmpty && keyfileURLs.isEmpty {
            status = "Type the volume password, or add a keyfile."
            return
        }
        if mountedVolumes.count >= mountSlots {
            status = "This session already has 8 volumes mounted. Dismount one first."
            return
        }
        if mountedVolumes.contains(where: { $0.url.path == path }) {
            status = "That container is already mounted. Switch to it on the Mounted tab."
            return
        }
        beginWork("Opening volume…")
        showOpenAnother = false
        let backup = useBackupHeader
        let inPlace = InPlaceContainer.isInPlace(url)
        let tooBig = !readOnlyOpen
        let readOnly = readOnlyOpen || inPlace
        let tcMode = trueCryptMode
        let pimText = pim
        let pimValue = Pim.value(pimText)
        let keys = keyfileURLs
        let protect = protectHidden
        let hiddenPw = hiddenProtectPassword
        let hiddenPimValue = Pim.value(hiddenProtectPim)
        DispatchQueue.global(qos: .userInitiated).async {
            let keyfilePaths = keys.map(\.path)
            var error: Int32 = 0
            var opened: OpaquePointer?
            let handle = VcMobileBridge.open(
                path: path,
                password: text,
                pim: tcMode ? 0 : pimValue,
                keyfiles: keyfilePaths,
                useBackupHeader: backup,
                readOnly: readOnly,
                protectHidden: protect,
                hiddenPassword: protect ? hiddenPw : "",
                hiddenPim: protect ? hiddenPimValue : 0,
                error: &error
            )
            DispatchQueue.main.async {
                endWork()
                guard let handle else {
                    status = openErrorMessage(error)
                    return
                }
                opened = handle
                var mounted = false
                defer {
                    if !mounted, let opened {
                        VcMobileBridge.close(opened)
                        if !status.contains("(code ") {
                            status = "Open failed. The volume was not left mounted. (code -8)"
                        }
                    }
                }
                persistActiveMount()
                switch VcMobileBridge.listDir(handle, path: "/") {
                case .failure(let err):
                    status = listErrorMessage(err.rawValue)
                case .success(let listed):
                    let truncated = listed.contains { $0.name == "!truncated!" }
                    let files = listed.filter { $0.name != "!truncated!" }
                    mountedVolumes.append(
                        MountedVolume(
                            handle: handle,
                            sourceURL: picked?.source ?? sourceURL,
                            url: url,
                            label: picked?.name ?? url.lastPathComponent,
                            dirPath: "",
                            entries: files,
                            truncated: truncated,
                            readOnly: readOnly,
                            space: spaceLine(handle),
                            picked: picked
                        )
                    )
                    // The open volume has its own descriptor.
                    if inPlace { InPlaceContainer.release() }
                    activeMountIndex = mountedVolumes.count - 1
                    volumeHandle = handle
                    dirPath = ""
                    entries = files
                    listTruncated = truncated
                    selectedNames = []
                    headerKeyfileURLs = keys
                    rememberUnlock(text, pimText, key: HeaderCommit.key(picked?.source ?? sourceURL))
                    wipeUnlockForm()
                    mounted = true
                    selectedTab = 2
                    bumpIdle()
                    var msg = "Mounted in this app. Size \(VcMobileBridge.size(handle)) bytes. Slots are on the Mounted tab. Tap Open on a folder, or select files. Copy to volume moves selected files into another mounted container."
                    if inPlace {
                        msg = InPlaceContainer.mounted(tooBig: tooBig) + " " + msg
                    } else if readOnly {
                        msg = "Read-only. Writes are refused. " + msg
                    }
                    if mountedVolumes.count > 1 {
                        msg = "\(mountedVolumes.count) volumes mounted. " + msg
                    }
                    if protect { msg = "Hidden volume is being protected against damage. " + msg }
                    if truncated { msg += " Listing truncated at \(VC_LIST_UI_MAX) entries. Tap Load more." }
                    status = msg
                }
            }
        }
    }

    func wipeFile(_ url: URL) {
        PlainWipe.wipe(url)
        // A share or device copy sits alone in its own vc-out- folder (#35).
        let parent = url.deletingLastPathComponent()
        if parent.lastPathComponent.hasPrefix("vc-out-") {
            PlainWipe.wipe(parent)
        }
    }

    func wipeSessionFiles() {
        lastPlain.forEach { wipeFile($0) }
        InAppPreview.wipe()
        let tmp = FileManager.default.temporaryDirectory
        let unwrapped = tmp.appendingPathComponent("unwrapped", isDirectory: true)
        if let files = try? FileManager.default.contentsOfDirectory(at: unwrapped, includingPropertiesForKeys: nil) {
            files.forEach { wipeFile($0) }
        }
        try? FileManager.default.removeItem(at: unwrapped)
        if let files = try? FileManager.default.contentsOfDirectory(at: tmp, includingPropertiesForKeys: nil) {
            for url in files {
                let name = url.lastPathComponent
                if name.hasPrefix("vcbio-") ||
                    name.hasPrefix("vc-in-") ||
                    name.hasPrefix("wrap-in-") ||
                    name.hasPrefix("xfer-") ||
                    name.hasPrefix("hash-") ||
                    name.hasPrefix("vc-out-") ||
                    name == "vcport-biometric.key" {
                    wipeFile(url)
                }
            }
        }
    }

    func closeVolume() {
        for vol in mountedVolumes {
            VcMobileBridge.close(vol.handle)
        }
        clearMountedVolumeState()
    }

    private func clearMountedVolumeState() {
        mountedVolumes = []
        activeMountIndex = 0
        volumeHandle = nil
        entries = []
        dirPath = ""
        listTruncated = false
        selectedNames = []
        previewItem = nil
        InAppPreview.wipe()
    }

    private func mountedCachePath(_ path: String) -> Bool {
        path.hasPrefix(FileManager.default.temporaryDirectory.path)
    }

    private func shouldWriteBackMounted(_ vol: MountedVolume) -> Bool {
        if vol.readOnly { return false }
        if vol.picked == nil { return false }
        if !mountedCachePath(vol.url.path) { return false }
        return vol.sourceURL != vol.url
    }

    /// Flush, then save the app copy back to the picked file. ContainerSync
    /// writes a verified full copy beside the original and swaps it in, or,
    /// for big containers and drives that grant only the picked file, writes
    /// the changed chunks in place and reads them back. It refuses when the
    /// drive is gone or the file changed elsewhere since it was copied.
    private func writeBackMountedCache(_ vol: MountedVolume, flush: Bool, wipeCache: Bool) -> ContainerSync.Outcome {
        if !shouldWriteBackMounted(vol) { return .unchanged }
        guard let picked = vol.picked else { return .unchanged }
        if flush {
            VcMobileBridge.flush(vol.handle)
        }
        let cache = vol.url
        let phase = "Saving \(vol.label)"
        let outcome = ContainerSync.save(cache: cache, to: picked) { pct in
            VcMobileBridge.setProgress(Int32(pct), phase: phase)
        }
        if outcome.saved && wipeCache { wipeFile(cache) }
        return outcome
    }

    /// Runs off the main queue after a change inside a volume. A failed save
    /// marks the slot unsaved until Save again or a later save succeeds (#5).
    private func autoSaveSaveWarning(handles: Set<OpaquePointer>) -> String? {
        var failed: [(id: UUID, label: String, outcome: ContainerSync.Outcome)] = []
        var saved: [UUID] = []
        for handle in handles {
            guard let vol = mountedVolumes.first(where: { $0.handle == handle }) else { continue }
            if !shouldWriteBackMounted(vol) { continue }
            let outcome = writeBackMountedCache(vol, flush: true, wipeCache: false)
            if outcome.saved {
                saved.append(vol.id)
            } else {
                failed.append((vol.id, vol.label, outcome))
            }
        }
        let warning = MountReport.saveFailure(failed.map(\.label), outcome: failed.first?.outcome)
        let savedIDs = saved
        let failedVols = failed
        DispatchQueue.main.async {
            for id in savedIDs { markSaved(id) }
            for f in failedVols {
                markUnsaved(f.id, note: MountReport.saveFailure([f.label], outcome: f.outcome) ?? "")
            }
        }
        return warning
    }

    func markSaved(_ id: UUID) {
        guard let i = mountedVolumes.firstIndex(where: { $0.id == id }) else { return }
        mountedVolumes[i].unsaved = false
        mountedVolumes[i].unsavedNote = ""
        mountedVolumes[i].dismountRefused = false
    }

    func markUnsaved(_ id: UUID, note: String) {
        guard let i = mountedVolumes.firstIndex(where: { $0.id == id }) else { return }
        mountedVolumes[i].unsaved = true
        mountedVolumes[i].unsavedNote = note
    }

    /// Save again from the unsaved banner, with the volume still open.
    func saveMountedAgain(_ index: Int) {
        guard mountedVolumes.indices.contains(index) else { return }
        let vol = mountedVolumes[index]
        beginWork("Saving \(vol.label)…")
        DispatchQueue.global(qos: .userInitiated).async {
            let outcome = writeBackMountedCache(vol, flush: true, wipeCache: false)
            DispatchQueue.main.async {
                endWork()
                if outcome.saved {
                    markSaved(vol.id)
                    status = "Saved \(vol.label) to the original file."
                } else {
                    let note = MountReport.saveFailure([vol.label], outcome: outcome) ?? ""
                    markUnsaved(vol.id, note: note)
                    status = note
                }
            }
        }
    }

    private func saveAndCloseMounted(_ vol: MountedVolume) -> (saved: Bool, hadSource: Bool) {
        VcMobileBridge.close(vol.handle)
        if !shouldWriteBackMounted(vol) {
            return (true, false)
        }
        return (writeBackMountedCache(vol, flush: false, wipeCache: true).saved, true)
    }

    private func dismountStatusMessage(_ label: String, remaining: Int, outcome: (saved: Bool, hadSource: Bool)) -> String {
        MountReport.dismount(
            label: label,
            remaining: remaining,
            hadSource: outcome.hadSource,
            saved: outcome.saved
        )
    }

    private func finishDismountAt(_ index: Int, victim: MountedVolume, outcome: (saved: Bool, hadSource: Bool)) {
        guard let idx = mountedVolumes.firstIndex(where: { $0.id == victim.id }) else { return }
        mountedVolumes.remove(at: idx)
        hashResult = ""
        if mountedVolumes.isEmpty {
            activeMountIndex = 0
            volumeHandle = nil
            entries = []
            dirPath = ""
            listTruncated = false
            selectedNames = []
            completeSessionReset(
                dismountStatusMessage(victim.label, remaining: 0, outcome: outcome) +
                    " Session cleared."
            )
            return
        }
        let next: Int
        if idx < activeMountIndex {
            next = max(0, activeMountIndex - 1)
        } else if idx == activeMountIndex {
            next = min(activeMountIndex, mountedVolumes.count - 1)
        } else {
            next = activeMountIndex
        }
        activeMountIndex = next
        let v = mountedVolumes[next]
        aimAtMount(v)
        volumeHandle = v.handle
        dirPath = v.dirPath
        entries = v.entries
        listTruncated = v.truncated
        selectedNames = []
        status = dismountStatusMessage(victim.label, remaining: mountedVolumes.count, outcome: outcome)
    }

    func persistActiveMount() {
        guard activeMountIndex < mountedVolumes.count else { return }
        mountedVolumes[activeMountIndex].dirPath = dirPath
        mountedVolumes[activeMountIndex].entries = entries
        mountedVolumes[activeMountIndex].truncated = listTruncated
    }

    func selectMount(_ index: Int) {
        guard index < mountedVolumes.count else { return }
        showOpenAnother = false
        persistActiveMount()
        activeMountIndex = index
        let v = mountedVolumes[index]
        volumeHandle = v.handle
        dirPath = v.dirPath
        entries = v.entries
        listTruncated = v.truncated
        selectedNames = []
        hashResult = ""
        aimAtMount(v)
    }

    /// Header tools, Volume properties and the picked-file save follow the
    /// slot on screen, not the last volume opened (#68).
    func aimAtMount(_ v: MountedVolume) {
        containerURL = v.url
        replacePickedContainer(v.picked)
    }

    func dismountMountedAt(_ index: Int) {
        persistActiveMount()
        guard index < mountedVolumes.count else { return }
        let victim = mountedVolumes[index]
        if shouldWriteBackMounted(victim) {
            beginWork("Saving and dismounting \(victim.label)…")
            DispatchQueue.global(qos: .userInitiated).async {
                // Save with the volume still open. If the drive is unplugged
                // or the save fails, keep the slot so the changes are not
                // lost; a second Dismount drops them (#5).
                let first = writeBackMountedCache(victim, flush: true, wipeCache: false)
                if !first.saved && !victim.dismountRefused {
                    DispatchQueue.main.async {
                        endWork()
                        let note = MountReport.saveFailure([victim.label], outcome: first) ?? ""
                        markUnsaved(victim.id, note: note)
                        if let i = mountedVolumes.firstIndex(where: { $0.id == victim.id }) {
                            mountedVolumes[i].dismountRefused = true
                        }
                        status = "\(note) Still mounted. Save again, or Dismount again to drop the changes."
                    }
                    return
                }
                let outcome = saveAndCloseMounted(victim)
                if !outcome.saved {
                    // Dismounted twice without a save: the person dropped the changes.
                    wipeFile(victim.url)
                }
                DispatchQueue.main.async {
                    endWork()
                    finishDismountAt(index, victim: victim, outcome: outcome)
                    releasePickedIfUnused(victim.picked)
                }
            }
        } else {
            let outcome = saveAndCloseMounted(victim)
            finishDismountAt(index, victim: victim, outcome: outcome)
        }
    }

    func transferBetweenVolumes(entries files: [VaultEntry], dest: MountedVolume, move: Bool) {
        guard let src = volumeHandle else {
            status = "Open a volume first."
            return
        }
        let toCopy = files.filter { !$0.isDir }
        guard !toCopy.isEmpty else {
            status = "Tap one or more files, then Copy to volume or Move to volume."
            return
        }
        persistActiveMount()
        let label = dest.label
        beginWork(
            toCopy.count == 1
                ? (move ? "Moving \(toCopy[0].name) to \(label)…" : "Copying \(toCopy[0].name) to \(label)…")
                : (move ? "Moving \(toCopy.count) files to \(label)…" : "Copying \(toCopy.count) files to \(label)…")
        )
        transferQueue.begin(toCopy.map { ($0.name, Int64(clamping: $0.size)) })
        publishTransferQueue()
        let srcDir = dirPath
        DispatchQueue.global(qos: .userInitiated).async {
            var copied = 0
            var moved = 0
            var lastError: String?
            for (index, entry) in toCopy.enumerated() {
                if !transferQueue.claim(index) {
                    publishTransferQueue()
                    break
                }
                publishTransferQueue()
                let temp = FileManager.default.temporaryDirectory
                    .appendingPathComponent("xfer-\(UUID().uuidString)")
                try? FileManager.default.removeItem(at: temp)
                var failed: String?
                guard let srcPath = joinDir(srcDir, entry.name) else {
                    failed = EntryName.refused
                    lastError = failed
                    transferQueue.finish(index, failed: failed)
                    publishTransferQueue()
                    continue
                }
                let rcExport = VcMobileBridge.exportFile(src, name: srcPath, dest: temp.path)
                if rcExport != 0 {
                    failed = extractErrorMessage(entry.name, rcExport)
                    lastError = failed
                } else {
                    let destDir = dest.dirPath.isEmpty ? "/" : dest.dirPath
                    let rcImport = VcMobileBridge.importFile(dest.handle, destDir: destDir, src: temp.path, destName: entry.name)
                    if rcImport != 0 {
                        failed = importErrorMessage(entry.name, rcImport, handle: dest.handle)
                        lastError = failed
                    } else {
                        copied += 1
                        if move, VcMobileBridge.deleteFile(src, path: srcPath) == 0 {
                            moved += 1
                        }
                    }
                }
                wipeFile(temp)
                transferQueue.finish(index, failed: failed)
                publishTransferQueue()
            }
            var saveHandles: Set<OpaquePointer> = []
            if copied > 0 { saveHandles.insert(dest.handle) }
            if move && moved > 0 { saveHandles.insert(src) }
            let saveWarning = saveHandles.isEmpty ? nil : autoSaveSaveWarning(handles: saveHandles)
            let cancelled = transferQueue.cancelRequested && copied < toCopy.count && lastError == nil
            DispatchQueue.main.async {
                clearTransferQueue()
                endWork()
                let base: String
                if cancelled && copied == 0 {
                    base = "Queue cancelled."
                } else if cancelled {
                    base = "Copied \(copied) of \(toCopy.count) file(s). Queue cancelled."
                } else if let lastError, copied == 0 {
                    base = lastError
                } else if move && moved < copied {
                    base = "Copied \(copied) file(s) into \(label). Could not delete \(copied - moved) from the source volume."
                } else if move && copied == toCopy.count {
                    base = "Moved \(copied) file(s) into \(label)."
                    selectedNames.subtract(toCopy.map(\.name))
                } else if copied == toCopy.count {
                    base = "Copied \(copied) file(s) into \(label)."
                } else {
                    base = "Copied \(copied) of \(toCopy.count) file(s) into \(label). \(lastError ?? "")"
                }
                status = saveWarning.map { "\(base) \($0)" } ?? base
                reloadDir(quiet: true)
                persistActiveMount()
                refreshMountedListing(dest)
            }
        }
    }

    func refreshMountedListing(_ dest: MountedVolume) {
        let path = dest.dirPath.isEmpty ? "/" : dest.dirPath
        switch VcMobileBridge.listDir(dest.handle, path: path) {
        case .failure:
            break
        case .success(let listed):
            let truncated = listed.contains { $0.name == "!truncated!" }
            let files = listed.filter { $0.name != "!truncated!" }
            if let i = mountedVolumes.firstIndex(where: { $0.id == dest.id }) {
                mountedVolumes[i].entries = files
                mountedVolumes[i].truncated = truncated
                mountedVolumes[i].space = spaceLine(dest.handle)
            }
        }
    }

    /// Home / app switcher: close a mounted volume. Keep the Create wizard
    /// (generated passwords, nested volume options, basket) so Copy once
    /// keyfile) so Copy once can be pasted into Notes and creation can
    /// continue. Dismount / Panic still call lockSession().
    func dismountOnLeave() {
        transferQueue.requestCancel()
        let wasOpen = volumeHandle != nil || !mountedVolumes.isEmpty
        var failedLabels: [String] = []
        var worst: ContainerSync.Outcome?
        let leaving = mountedVolumes
        let background = wasOpen
            ? UIApplication.shared.beginBackgroundTask(withName: "vcport-save", expirationHandler: nil)
            : .invalid
        if wasOpen {
            for vol in leaving {
                let outcome = saveAndCloseMounted(vol)
                if outcome.hadSource && !outcome.saved {
                    failedLabels.append(vol.label)
                    if worst != .partlyWritten { worst = vol.picked?.lastOutcome }
                }
            }
        }
        clearMountedVolumeState()
        leaving.forEach { releasePickedIfUnused($0.picked) }
        // Keep no file on a drive open in the background. Open volume opens it again.
        InPlaceContainer.release()
        if background != .invalid { UIApplication.shared.endBackgroundTask(background) }
        password = ""
        hiddenProtectPassword = ""
        newPassword = ""
        pim = "0"
        hiddenProtectPim = "0"
        newPim = "0"
        // #40: wipe the decrypted share copies before dropping the list, as
        // lock and panic do (and as Android's leave path does).
        lastPlain.forEach { wipeFile($0) }
        lastPlain = []
        forgetUnlock()
        if let next = MountLeave.status(
            wasOpen: wasOpen,
            failedLabels: failedLabels,
            statusAlreadyPanic: status.hasPrefix("Panic"),
            outcome: worst
        ) {
            status = next
        }
    }

    func isTemporaryContainer(_ url: URL) -> Bool {
        let path = url.path
        return path.contains("/tmp/") ||
            path.contains("/Caches/") ||
            path.contains("/TemporaryItems/") ||
            path.contains(FileManager.default.temporaryDirectory.path)
    }

    func fileSize(_ url: URL) -> Int64 {
        (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize).map { Int64($0) } ?? 0
    }

    func parseSizeBytes(amount: String, unit: SizeUnit) -> UInt64? {
        let digits = amount.filter(\.isNumber)
        guard let n = UInt64(digits), n > 0 else { return nil }
        return SizeUnit.toBytes(amount: n, unit: unit)
    }

    func syncCreateSizeFromBasket() {
        guard !basketURLs.isEmpty else { return }
        let hidden: UInt64
        if createHidden, let n = parseSizeBytes(amount: createHiddenSizeAmount, unit: createHiddenSizeUnit) {
            hidden = n
        } else {
            hidden = 0
        }
        let asked = parseSizeBytes(amount: createSizeAmount, unit: createSizeUnit) ?? SizeUnit.minVolume
        let bytes = volumeBytesForBasket(asked: max(asked, SizeUnit.minVolume), urls: basketURLs, hiddenBytes: hidden)
        let (n, unit) = SizeUnit.fit(bytes)
        createSizeAmount = String(n)
        createSizeUnit = unit
    }

    func volumeBytesForBasket(asked: UInt64, urls: [URL], hiddenBytes: UInt64) -> UInt64 {
        var payload: UInt64 = 0
        for url in urls {
            let n = fileSize(url)
            payload += n > 0 ? UInt64(n) : (1 << 20)
        }
        let overhead: UInt64 = urls.isEmpty ? 0 : (5 << 20)
        let need = payload + overhead + hiddenBytes
        var bytes = max(max(asked, need), SizeUnit.minVolume)
        if hiddenBytes > 0 {
            bytes = max(bytes, hiddenBytes * 2 + SizeUnit.minVolume)
        }
        return bytes
    }

    func basketSummary(_ urls: [URL]) -> String {
        var bytes: Int64 = 0
        var unknown = false
        for url in urls {
            let n = fileSize(url)
            if n > 0 { bytes += n } else { unknown = true }
        }
        let size = (unknown && bytes == 0) ? "size unknown" : SizeUnit.formatBytes(UInt64(max(bytes, 0)))
        let files = urls.count == 1 ? "1 file" : "\(urls.count) files"
        let hidden: UInt64
        if createHidden, let n = parseSizeBytes(amount: createHiddenSizeAmount, unit: createHiddenSizeUnit) {
            hidden = n
        } else {
            hidden = 0
        }
        let need = volumeBytesForBasket(asked: SizeUnit.minVolume, urls: urls, hiddenBytes: hidden)
        return "\(files), about \(size). Volume will be at least \(SizeUnit.formatBytes(need))."
    }

    func shortHex(_ hex: String) -> String {
        guard hex.count >= 12 else { return hex }
        return "\(hex.prefix(8))…\(hex.suffix(4))"
    }

    func shortHash(_ hex: String?) -> String {
        guard let hex else { return "SHA-256 …" }
        return "SHA-256 \(shortHex(hex))"
    }

    func sha256Path(_ path: String) -> String? {
        guard let handle = try? FileHandle(forReadingFrom: URL(fileURLWithPath: path)) else { return nil }
        defer { try? handle.close() }
        var hasher = SHA256()
        while true {
            let data = handle.readData(ofLength: 64 * 1024)
            if data.isEmpty { break }
            hasher.update(data: data)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }

    func sha256Streaming(_ url: URL, index: Int, totalFiles: Int, name: String) -> String? {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return nil }
        defer { try? handle.close() }
        var hasher = SHA256()
        let total = max((try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 1, 1)
        var hashed = 0
        while true {
            let data = handle.readData(ofLength: 64 * 1024)
            if data.isEmpty { break }
            hasher.update(data: data)
            hashed += data.count
            let filePct = ((index * 100) + ((hashed * 100) / total)) / max(totalFiles, 1)
            VcMobileBridge.setProgress(Int32(min(max(filePct, 0), 99)), phase: "Hashing \(index + 1) of \(totalFiles): \(name)")
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }

    func sha256File(_ url: URL) -> String? {
        let accessed = url.startAccessingSecurityScopedResource()
        defer {
            if accessed { url.stopAccessingSecurityScopedResource() }
        }
        return sha256Path(url.path)
    }

    func writeBasketProof(_ handle: OpaquePointer, urls: [URL], hashes: [String: String]) {
        let lines = urls.compactMap { url -> String? in
            let hex = hashes[url.path] ?? sha256File(url)
            guard let hex else { return nil }
            return "\(hex)  \(url.lastPathComponent)"
        }
        guard !lines.isEmpty else { return }
        let proof = FileManager.default.temporaryDirectory.appendingPathComponent("BASKET.sha256")
        try? (lines.joined(separator: "\n") + "\n").write(to: proof, atomically: true, encoding: .utf8)
        _ = VcMobileBridge.importFile(handle, destDir: "/", src: proof.path, destName: "BASKET.sha256")
        wipeFile(proof)
    }

    func uniqueDestName(_ raw: String, used: inout Set<String>) -> String {
        var name = raw.replacingOccurrences(of: "/", with: "_")
        if name.isEmpty { name = "file" }
        if !used.contains(name) {
            used.insert(name)
            return name
        }
        let ns = name as NSString
        let ext = ns.pathExtension
        let stem = ext.isEmpty ? name : ns.deletingPathExtension
        var n = 2
        while true {
            let cand = ext.isEmpty ? "\(stem)-\(n)" : "\(stem)-\(n).\(ext)"
            if !used.contains(cand) {
                used.insert(cand)
                return cand
            }
            n += 1
        }
    }

    func importURLIntoVolume(_ handle: OpaquePointer, _ url: URL, used: inout Set<String>) -> String? {
        let name = uniqueDestName(url.lastPathComponent, used: &used)
        let accessed = url.startAccessingSecurityScopedResource()
        defer {
            if accessed { url.stopAccessingSecurityScopedResource() }
        }
        var temp: URL?
        let srcPath: String
        if url.isFileURL, FileManager.default.isReadableFile(atPath: url.path) {
            srcPath = url.path
        } else if let copied = copyScopedFile(url) {
            temp = copied
            srcPath = copied.path
        } else {
            return "Could not read \(url.lastPathComponent). Pick it again from Files."
        }
        let rc = VcMobileBridge.importFile(handle, destDir: "/", src: srcPath, destName: name)
        if let temp { wipeFile(temp) }
        if rc == 0 { return nil }
        return importErrorMessage(name, rc, handle: handle)
    }

    func discardPendingCreate() {
        if let url = pendingCreateURL, isTemporaryContainer(url) {
            wipeFile(url)
        }
        pendingCreateURL = nil
        status =
            "Save cancelled. The unsaved volume was removed from app cache. Nothing is selected — choose a container or create again."
    }

    /// After a successful Files save: forget create/open secrets, drop the
    /// selected container, and wipe the temporary create copy. The user picks
    /// the saved file with Choose container.
    func wipeCreateSecrets(statusMessage: String = "") {
        let keys = keyfileURLs + hiddenKeyfileURLs + headerKeyfileURLs
        let tmp = FileManager.default.temporaryDirectory.path
        for url in keys where url.path.hasPrefix(tmp) {
            wipeFile(url)
        }
        // Only the new volume's cache. containerURL can be a mounted slot's
        // cache, and wiping it drops that volume's changes (#67).
        if let url = containerURL, isTemporaryContainer(url),
           url != pendingCreateURL,
           !mountedVolumes.contains(where: { $0.url.standardizedFileURL == url.standardizedFileURL }) {
            wipeFile(url)
        }
        if let url = pendingCreateURL, isTemporaryContainer(url),
           !mountedVolumes.contains(where: { $0.url.standardizedFileURL == url.standardizedFileURL }) {
            wipeFile(url)
        }
        completeSessionReset(statusMessage)
    }

    func completeSessionReset(_ statusMessage: String) {
        password = ""
        holdLock = false
        createPassword = ""
        createHiddenPassword = ""
        hiddenProtectPassword = ""
        newPassword = ""
        pim = "0"
        createPim = "0"
        createHiddenPim = "0"
        hiddenProtectPim = "0"
        newPim = "0"
        keyfileURLs = []
        headerKeyfileURLs = []
        hiddenKeyfileURLs = []
        basketHashes = [:]
        basketURLs = []
        createHidden = false
        createCipher = VcMobileBridge.defaultCipher
        createKdf = VcMobileBridge.defaultKdf
        createFilesystem = "FAT"
        createFileName = "volume.hc"
        createFullFormat = false
        createSizeAmount = "16"
        createSizeUnit = .mib
        createHiddenSizeAmount = "4"
        createHiddenSizeUnit = .mib
        entropyPercent = 0
        entropyMarks = []
        VcMobileBridge.resetEntropy()
        containerURL = nil
        replacePickedContainer(nil)
        // Issue #61: give back Files grants for keyfiles, basket, and picks.
        ScopedGrants.shared.releaseAll(keeping: mountedVolumes.compactMap { $0.picked?.source })
        pendingCreateURL = nil
        incomingFile = nil
        entries = []
        dirPath = ""
        listTruncated = false
        lastPlain.forEach { wipeFile($0) } // #40: never drop the list without wiping
        lastPlain = []
        selectedNames = []
        clearMountOptions()
        hashResult = ""
        pimEstimateResult = ""
        forgetUnlock()
        selectedTab = 0
        clearTransferQueue()
        sessionResetPulse += 1
        sessionResetFlash = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.7) {
            sessionResetFlash = false
        }
        if !status.hasPrefix("Panic") && !statusMessage.isEmpty {
            status = statusMessage
        }
    }

    func clearMountOptions() {
        useBackupHeader = false
        readOnlyOpen = false
        trueCryptMode = false
        protectHidden = false
        headerKeyfileURLs = []
    }

    func lockSession(
        finishStatus: String =
            "Dismounted. Session cleared."
    ) {
        // #60: a copied generated password does not outlive the session.
        SensitivePaste.forgetOwn()
        let volumes = mountedVolumes
        let saving = !volumes.isEmpty
        if !saving {
            // Nothing to save: reset now, on main. A deferred reset could land
            // after the person (or a test) picks the next container and wipe
            // that new selection.
            clearMountedVolumeState()
            wipeSessionFiles()
            let reported = MountReport.lockStatus(finishStatus, failedLabels: [])
            completeSessionReset(reported)
            return
        }
        beginWork("Saving and dismounting…")
        // Screen lock and idle can fire as the app leaves the foreground; ask
        // for time so a save to a slow USB drive is not suspended half-way.
        let background = UIApplication.shared.beginBackgroundTask(withName: "vcport-save", expirationHandler: nil)
        DispatchQueue.global(qos: .userInitiated).async {
            var failedLabels: [String] = []
            var worst: ContainerSync.Outcome?
            for vol in volumes {
                let outcome = saveAndCloseMounted(vol)
                if outcome.hadSource && !outcome.saved {
                    failedLabels.append(vol.label)
                    if worst != .partlyWritten { worst = vol.picked?.lastOutcome }
                }
            }
            let reported = MountReport.lockStatus(finishStatus, failedLabels: failedLabels, outcome: worst)
            DispatchQueue.main.async {
                if background != .invalid { UIApplication.shared.endBackgroundTask(background) }
                clearMountedVolumeState()
                endWork()
                wipeSessionFiles()
                completeSessionReset(reported)
            }
        }
    }

    /// Full closer: idle, screen-lock, Tools wipe-cache, Dismount.
    /// Home / Recents uses dismountOnLeave so Create can continue. Panic adds
    /// Hardening.panic after lock. Do not grow a fifth path.
    func closeOpenVolumes(_ reason: String) {
        transferQueue.requestCancel()
        // lockSession resets at once when nothing is mounted and would never
        // end this work, so only show progress when there is a save to wait on.
        if !mountedVolumes.isEmpty {
            beginWork(reason)
            VcMobileBridge.setProgress(100, phase: reason)
        }
        lockSession(finishStatus: reason)
    }

    /// Fast order: stop copies, close volumes (keys leave RAM), clear typed
    /// secrets and Face ID factors, then unlink leftovers. Zero overwrite of
    /// leftovers runs on a background queue after this returns. No copy back
    /// to the picked file: unsaved changes are dropped on purpose.
    func panicWipe() {
        transferQueue.requestCancel()
        // Collect picked files before closing clears the mounted list.
        let picks = mountedVolumes.compactMap(\.picked) + [pickedContainer].compactMap { $0 }
        closeAllForPanic()
        clearTransferQueue()
        // No save back. Drop every picked file and Files grant (#61). This runs
        // before the keyfile/basket grant release below, which then no longer
        // sees containerURL, so no grant is released twice.
        picks.forEach { $0.forget() }
        InPlaceContainer.release()
        pickedContainer = nil
        containerURL = nil
        ScopedGrants.shared.releaseAll()
        password = ""
        holdLock = false
        createPassword = ""
        createHiddenPassword = ""
        hiddenProtectPassword = ""
        newPassword = ""
        pim = "0"
        newPim = "0"
        createPim = "0"
        hiddenProtectPim = "0"
        entries = []
        dirPath = ""
        // Issue #66: drop every picked factor and the selected container, so
        // the next Open or Create cannot reuse keyfiles the person did not
        // pick again. Their security-scoped grants were all given back above
        // by ScopedGrants.releaseAll (each grant once, counted).
        keyfileURLs = []
        hiddenKeyfileURLs = []
        basketURLs = []
        basketHashes = [:]
        containerURL = nil
        pendingCreateURL = nil
        incomingFile = nil
        clearMountOptions()
        forgetUnlock()
        SensitivePaste.forget()
        BiometricStore.deleteAll()
        previewItem = nil
        InAppPreview.wipe()
        lastPlain.forEach { PanicShred.shredOne($0) }
        lastPlain = []
        PanicShred.sweepLeftovers()
        status = "Panic wipe complete. Volumes closed. Cache, clipboard, and leftovers are gone."
    }

    /// The one place panic closes every volume. Close waits for or cancels a
    /// running copy once the per-volume lock lands in native code.
    func closeAllForPanic() {
        // Cancel every running copy/wipe and close every live native volume at
        // once. closeVolume then clears our list; a second close is a no-op.
        VcMobileBridge.closeAll()
        closeVolume()
    }

    func startInAppPreview() {
        guard FossConfig.enableInAppPreview else {
            status = "In-app preview is off in this build."
            return
        }
        guard let handle = volumeHandle else {
            status = "Open a volume first."
            return
        }
        let files = entries.filter { selectedNames.contains($0.name) && !$0.isDir }
        guard files.count == 1, let entry = files.first else {
            status = "Tap one file, then View in app. Preview stays inside VC Port (not VLC or Files)."
            return
        }
        guard let volumePath = joinDir(dirPath, entry.name) else {
            status = EntryName.refused
            return
        }
        beginWork("Opening \(entry.name) in this app…")
        DispatchQueue.global(qos: .userInitiated).async {
            let result = InAppPreview.materializeResult(handle: handle, volumePath: volumePath, name: entry.name)
            DispatchQueue.main.async {
                endWork()
                guard let dest = result.url else {
                    status = result.rc == InAppPreview.rcTooLarge
                        ? "\(entry.name) is over 64 MiB, too large to preview in-app. Nothing was written."
                        : "Could not preview \(entry.name) in-app. Export failed (code \(result.rc))."
                    return
                }
                previewItem = InAppPreviewItem(url: dest, name: entry.name)
                status = "Viewing \(entry.name) in this app. Not VLC or Files."
            }
        }
    }

    func shareVaultFiles(_ files: [VaultEntry]) {
        guard let handle = volumeHandle else {
            status = "Open a volume first."
            return
        }
        let toShare = files.filter { !$0.isDir }
        if toShare.isEmpty {
            status = "Tap one or more files in the volume, then Share decrypted."
            return
        }
        if toShare.contains(where: { !EntryName.isSafe($0.name) }) {
            status = EntryName.refused
            return
        }
        let dir = dirPath
        beginWork("Preparing \(toShare.count) decrypted file(s)…")
        DispatchQueue.global(qos: .userInitiated).async {
            var dests: [URL] = []
            for entry in toShare {
                // #35: own random folder in tmp; the listed name is never a host path.
                let dest = EntryName.tempCopy(named: entry.name)
                let rc = EntryName.join(dir, entry.name).map {
                    VcMobileBridge.exportFile(handle, name: $0, dest: dest.path)
                } ?? Int32(-4) // VC_ERR_ARGUMENT: refused before any native call
                if rc != 0 {
                    wipeFile(dest)
                    dests.forEach { wipeFile($0) }
                    DispatchQueue.main.async {
                        endWork()
                        status = extractErrorMessage(entry.name, rc)
                    }
                    return
                }
                dests.append(dest)
            }
            DispatchQueue.main.async {
                endWork()
                // #40: a second share must not orphan the first share's copies.
                lastPlain.filter { !dests.contains($0) }.forEach { wipeFile($0) }
                lastPlain = dests
                status = "Share \(dests.map(\.lastPathComponent).joined(separator: ", ")) with WhatsApp, Mail, Drive, or any app."
                SystemShare.present(items: dests)
            }
        }
    }

    func importFromDevice(_ urls: [URL], move: Bool) {
        guard let handle = volumeHandle else {
            status = "Open a volume first."
            return
        }
        if urls.isEmpty { return }
        let verb = move ? "Moving" : "Copying"
        beginWork(urls.count == 1 ? "\(verb) from device…" : "\(verb) \(urls.count) files from device…")
        transferQueue.begin(urls.map { url in
            let bytes = (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize).map(Int64.init) ?? 0
            return (url.lastPathComponent, bytes)
        })
        publishTransferQueue()
        let destDir = dirPath.isEmpty ? "/" : dirPath
        var used = Set(entries.filter { !$0.isDir }.map(\.name))
        DispatchQueue.global(qos: .userInitiated).async {
            var copied = 0
            var moved = 0
            var lastError: String?
            var moveSources: [URL] = []
            for (index, url) in urls.enumerated() {
                if !transferQueue.claim(index) {
                    publishTransferQueue()
                    break
                }
                publishTransferQueue()
                let accessed = url.startAccessingSecurityScopedResource()
                defer {
                    if accessed { url.stopAccessingSecurityScopedResource() }
                }
                let name = uniqueDestName(url.lastPathComponent, used: &used)
                var temp: URL?
                var failed: String?
                let srcPath: String
                if url.isFileURL, FileManager.default.isReadableFile(atPath: url.path) {
                    srcPath = url.path
                } else if let copiedUrl = copyScopedFile(url) {
                    temp = copiedUrl
                    srcPath = copiedUrl.path
                } else {
                    failed = "Could not read \(url.lastPathComponent). Pick it again from Files."
                    lastError = failed
                    srcPath = ""
                }
                if failed == nil {
                    let rc = VcMobileBridge.importFile(handle, destDir: destDir, src: srcPath, destName: name)
                    if rc != 0 {
                        failed = importErrorMessage(name, rc, handle: handle)
                        lastError = failed
                    } else {
                        copied += 1
                        if move { moveSources.append(url) }
                    }
                }
                if let temp {
                    wipeFile(temp)
                }
                transferQueue.finish(index, failed: failed)
                publishTransferQueue()
            }
            let saveWarning = copied > 0 ? autoSaveSaveWarning(handles: [handle]) : nil
            // Issue #71: delete the originals only once the container holding
            // the copies is saved. A failed save leaves them where they were.
            if saveWarning == nil {
                for url in moveSources {
                    let accessed = url.startAccessingSecurityScopedResource()
                    if (try? FileManager.default.removeItem(at: url)) != nil { moved += 1 }
                    if accessed { url.stopAccessingSecurityScopedResource() }
                }
            }
            let cancelled = transferQueue.cancelRequested && copied < urls.count && lastError == nil
            DispatchQueue.main.async {
                clearTransferQueue()
                endWork()
                let base: String
                if cancelled && copied == 0 {
                    base = "Queue cancelled."
                } else if cancelled {
                    base = "Copied \(copied) of \(urls.count) file(s). Queue cancelled."
                } else if lastError != nil && copied == 0 {
                    base = lastError ?? "Could not copy that file into the volume."
                } else if move && copied > 0 && saveWarning != nil {
                    base = "Copied \(copied) file(s) into the volume. Originals kept because the container was not saved."
                } else if move && moved < copied {
                    base = "Copied \(copied) file(s) into the volume. Could not delete the original; remove it in Files if you meant a move."
                } else if move && copied == urls.count {
                    base = "Moved \(copied) file(s) into the volume."
                } else if copied == urls.count {
                    base = "Copied \(copied) file(s) from the device into this folder."
                } else {
                    base = "Copied \(copied) of \(urls.count) file(s) into the volume. \(lastError ?? "")"
                }
                status = saveWarning.map { "\(base) \($0)" } ?? base
                if copied > 0 { reloadDir() }
            }
        }
    }

    func copySelectedToDevice(move: Bool) {
        guard volumeHandle != nil else {
            status = "Open a volume first."
            return
        }
        let files = entries.filter { selectedNames.contains($0.name) && !$0.isDir }
        guard !files.isEmpty else {
            status = move
                ? "Tap one or more files in the volume, then Move to device."
                : "Tap one or more files in the volume, then Copy to device."
            return
        }
        exportToDevice(files, move: move)
    }

    func exportToDevice(_ files: [VaultEntry], move: Bool) {
        guard let handle = volumeHandle else {
            status = "Open a volume first."
            return
        }
        let verb = move ? "Moving" : "Copying"
        beginWork(files.count == 1 ? "\(verb) \(files[0].name) to device…" : "\(verb) \(files.count) files to device…")
        transferQueue.begin(files.map { ($0.name, Int64(clamping: $0.size)) })
        publishTransferQueue()
        DispatchQueue.global(qos: .userInitiated).async {
            var dests: [(VaultEntry, URL)] = []
            var lastError: String?
            for (index, entry) in files.enumerated() {
                if !transferQueue.claim(index) {
                    publishTransferQueue()
                    break
                }
                publishTransferQueue()
                let dest = EntryName.tempCopy(named: entry.name)
                guard let volumePath = joinDir(dirPath, entry.name) else {
                    lastError = EntryName.refused
                    wipeFile(dest)
                    transferQueue.finish(index, failed: lastError)
                    publishTransferQueue()
                    continue
                }
                let rc = VcMobileBridge.exportFile(handle, name: volumePath, dest: dest.path)
                if rc != 0 {
                    lastError = extractErrorMessage(entry.name, rc)
                    wipeFile(dest)
                    transferQueue.finish(index, failed: lastError)
                    publishTransferQueue()
                    continue
                }
                dests.append((entry, dest))
                transferQueue.finish(index, failed: nil)
                publishTransferQueue()
            }
            DispatchQueue.main.async {
                clearTransferQueue()
                endWork()
                if dests.isEmpty {
                    status = lastError ?? "Queue cancelled."
                    return
                }
                SystemFiles.exportCopy(urls: dests.map(\.1)) { saved in
                    if saved == nil {
                        status = files.count == 1
                            ? "Cancelled saving \(files[0].name)."
                            : "Cancelled saving \(files.count) files."
                        return
                    }
                    if move {
                        var deleted = 0
                        for (entry, _) in dests {
                            if let path = joinDir(dirPath, entry.name),
                               VcMobileBridge.deleteFile(handle, path: path) == 0 {
                                selectedNames.remove(entry.name)
                                deleted += 1
                            }
                        }
                        let base = deleted == dests.count
                            ? "Moved \(dests.count) file(s) to the device."
                            : "Copied \(dests.count) file(s) to the device, but could not remove \(dests.count - deleted) from the volume."
                        if deleted > 0 {
                            reloadDir()
                            // #55: the move out changed the volume; save it to the picked file now.
                            autoSaveThenReport(handle, base: base)
                        } else {
                            status = base
                        }
                    } else {
                        status = dests.count == 1
                            ? "Copied \(dests[0].0.name) to the device."
                            : "Copied \(dests.count) files to the device."
                    }
                }
            }
        }
    }

    func spaceLine(_ handle: OpaquePointer) -> String {
        VcMobileBridge.space(handle).map { SizeUnit.spaceLine(free: $0.free, total: $0.total) } ?? ""
    }

    func reloadDir(append: Bool = false, quiet: Bool = false) {
        guard let handle = volumeHandle else { return }
        if let i = mountedVolumes.firstIndex(where: { $0.handle == handle }) {
            mountedVolumes[i].space = spaceLine(handle)
        }
        if !append {
            hashResult = ""
        }
        let path = dirPath.isEmpty ? "/" : dirPath
        let offset = append ? Int32(entries.count) : 0
        switch VcMobileBridge.listDir(handle, path: path, offset: offset) {
        case .failure(let err):
            if !quiet { status = listErrorMessage(err.rawValue) }
        case .success(let listed):
            let truncated = listed.contains { $0.name == "!truncated!" }
            let files = listed.filter { $0.name != "!truncated!" }
            entries = append ? entries + files : files
            listTruncated = truncated
            persistActiveMount()
            if truncated { status = "Folder listing truncated at \(VC_LIST_UI_MAX) entries. Tap Load more." }
        }
    }

    /// In-volume path of a listed name, or nil when the name is not one safe component (#74 #35).
    func joinDir(_ dir: String, _ name: String) -> String? {
        EntryName.join(dir, name)
    }

    func parentDir(_ dir: String) -> String {
        EntryName.parent(dir)
    }

    /// #78: change folder only once the new listing is in. The folder path,
    /// the rows and the (cleared) selection change together, so an action
    /// never joins the new folder with a name picked in the old one, and a
    /// failed listing leaves the old folder and rows in place.
    func navigate(to target: String) {
        selectedNames = []
        hashResult = ""
        guard let handle = volumeHandle else { return }
        switch VcMobileBridge.listDir(handle, path: target.isEmpty ? "/" : target, offset: 0) {
        case .failure(let err):
            status = listErrorMessage(err.rawValue)
        case .success(let listed):
            let truncated = listed.contains { $0.name == "!truncated!" }
            dirPath = target
            entries = listed.filter { $0.name != "!truncated!" }
            listTruncated = truncated
            selectedNames = []
            persistActiveMount()
            if truncated { status = "Folder listing truncated at \(VC_LIST_UI_MAX) entries. Tap Load more." }
        }
    }

    /// Open a folder row; a crafted name is refused (#74).
    func openFolder(_ name: String) {
        guard let next = joinDir(dirPath, name) else {
            selectedNames = []
            status = EntryName.refused
            return
        }
        navigate(to: next)
    }

    func coded(_ code: Int32, _ message: String) -> String {
        "\(message) (code \(code))"
    }

    func createErrorMessage(_ code: Int32) -> String {
        switch code {
        case -7: return coded(code, "VeraCrypt self-test failed. This build will not create a volume.")
        case -6: return coded(code, "That cipher or KDF is not available in this build.")
        case -5: return coded(code, "Not enough memory to create the volume.")
        case -4: return coded(code, "Missing path, password, or size.")
        case -14: return coded(code, "The nested volume needs a different password or keyfiles than the outer volume. Nothing was written.")
        case -3: return coded(code, "The volume could not be formatted.")
        case -2: return coded(code, "Password or PIM was rejected.")
        case -1: return coded(code, "Could not write the container file.")
        default: return "Create failed (code \(code))."
        }
    }

    func openErrorMessage(_ code: Int32) -> String {
        switch code {
        case -2: return coded(code, "Wrong password, PIM, or keyfile mix.")
        case -6: return coded(code, "This container uses NTFS, ext, or another filesystem VC Port does not open. FAT and exFAT are supported.")
        case -7: return coded(code, "VeraCrypt self-test failed. This build will not open a volume.")
        case -1: return coded(code, "Could not read the container file.")
        case -3: return coded(code, "Not a VeraCrypt-compatible volume, or the header is damaged.")
        case -4: return coded(code, "Missing path or password argument.")
        case -5: return coded(code, "Not enough memory to open the volume.")
        default: return "Open failed (code \(code))."
        }
    }

    func listErrorMessage(_ code: Int32) -> String {
        switch code {
        case -6: return coded(code, "This container uses NTFS, ext, or another filesystem VC Port does not open. It is not damaged. FAT and exFAT work here.")
        case -4: return coded(code, "Could not list that folder path.")
        case -5: return coded(code, "Not enough memory to list the folder.")
        case -1: return coded(code, "Could not read the folder from the volume.")
        case -3: return coded(code, "Could not list files. The folder is not a readable FAT or exFAT directory.")
        case -12: return coded(code, "Could not list this folder. It is damaged or larger than FAT/exFAT allows, so it was not read in part. Nothing was changed. Check the volume on a computer.")
        default: return "Could not list files (code \(code))."
        }
    }

    func extractErrorMessage(_ name: String, _ rc: Int32) -> String {
        switch rc {
        case -6: return coded(rc, "Could not extract \(name). NTFS/ext are unsupported; FAT and exFAT work.")
        case -4: return coded(rc, "Could not extract \(name). Bad path.")
        case -5: return coded(rc, "Could not extract \(name). Not enough memory.")
        case -1: return coded(rc, "Could not extract \(name). Read failed.")
        case -2: return coded(rc, "Could not extract \(name). Wrong password or header.")
        case -3: return coded(rc, "Could not extract \(name). The file is not in this folder.")
        case -11: return coded(rc, "Stopped extracting \(name) because the volume closed.")
        case -12: return coded(rc, "Could not extract \(name). Its folder or cluster chain on the volume is damaged. Nothing was changed.")
        default: return "Could not extract \(name) (code \(rc))."
        }
    }

    func importErrorMessage(_ name: String, _ rc: Int32, handle: OpaquePointer? = nil) -> String {
        if let handle, VcMobileBridge.protectionTriggered(handle) {
            return coded(-10, "Hidden volume protection triggered. The outer volume is now write-protected until you dismount.")
        }
        switch rc {
        case -6: return coded(rc, "Could not copy \(name). Folders are not created this way.")
        case -4: return coded(rc, "Could not copy \(name). Bad name or path.")
        case -5: return coded(rc, "Could not copy \(name). Volume is full, or the file is larger than 4 GiB (FAT limit).")
        case -3: return coded(rc, "A file named \(name) already exists in this folder.")
        case -1: return coded(rc, "Could not copy \(name) into the volume.")
        case -2: return coded(rc, "Could not copy \(name). Wrong password or header.")
        case -11: return coded(rc, "Stopped copying \(name) because the volume closed. Nothing partial was left in it.")
        case -12: return coded(rc, "Could not change \(name). The folder on the volume is damaged or too large to read whole, so nothing was changed. Check the volume on a computer.")
        default: return "Could not copy \(name) (code \(rc))."
        }
    }

    func headerErrorMessage(_ rc: Int32) -> String {
        switch rc {
        case -4: return coded(rc, "Need a container path and at least a password or keyfile.")
        case -2: return coded(rc, "Wrong password, PIM, or keyfile mix.")
        case -1: return coded(rc, "Could not read or write the container. Close it first if it is open.")
        case -3: return coded(rc, "Not a VeraCrypt-compatible volume, or the header is damaged.")
        case -6: return coded(rc, "That KDF is not available in this build.")
        case -5: return coded(rc, "Not enough memory.")
        case -7: return coded(rc, "VeraCrypt self-test failed. This build will not change a header.")
        default: return "Header operation failed (code \(rc))."
        }
    }

    /// Key of the container the header tools act on: the picked file, else the selected path.
    var selectedContainerKey: String {
        HeaderCommit.key(activePicked?.source ?? containerURL)
    }

    /// #64: the remembered secret is used only while its own container is selected.
    var rememberedSecretApplies: Bool {
        HeaderCommit.secretApplies(rememberedFor: lastUnlockKey, selected: selectedContainerKey)
    }

    func unlockPassword() -> String {
        if !useTextPassword { return "" }
        if !password.isEmpty { return password }
        return rememberedSecretApplies ? lastUnlockPassword : ""
    }

    func unlockPimText() -> String {
        if password.isEmpty && !lastUnlockPassword.isEmpty && rememberedSecretApplies {
            return lastUnlockPim
        }
        return pim
    }

    func rememberUnlock(_ password: String, _ pimText: String, key: String) {
        lastUnlockPassword = password
        lastUnlockPim = pimText.isEmpty ? "0" : pimText
        lastUnlockKey = key
    }

    func forgetUnlock() {
        lastUnlockPassword = ""
        lastUnlockPim = "0"
        lastUnlockKey = ""
    }

    /// Clear Volume-tab unlock fields after a successful mount. Tools still uses lastUnlockPassword.
    func wipeUnlockForm() {
        password = ""
        pim = "0"
        hiddenProtectPassword = ""
        hiddenProtectPim = "0"
        useBackupHeader = false
        readOnlyOpen = false
        trueCryptMode = false
        protectHidden = false
    }

    func currentUnlockPaths() -> (password: String, pim: String, keyfiles: [String], temps: [URL])? {
        guard containerURL != nil || activePicked != nil else {
            status = "Select a container first."
            return nil
        }
        let text = unlockPassword()
        if text.isEmpty && keyfileURLs.isEmpty {
            status = "Enter the current password or keyfiles above."
            return nil
        }
        let temps: [URL] = []
        let paths = keyfileURLs.map(\.path)
        return (text, unlockPimText(), paths, temps)
    }

    func changeVolumePassword() {
        runChangeHeader(
            newPassword: newPassword,
            newKdf: "",
            keepKeyfiles: true,
            success: "Changed volume password. Open with the new password and the same keyfiles."
        )
    }

    func setHeaderKdf() {
        guard headerKdf != "(keep current)" else {
            status = "Pick a KDF other than keep current."
            return
        }
        runChangeHeader(
            newPassword: "",
            newKdf: headerKdf,
            keepKeyfiles: true,
            success: "Set header key derivation algorithm to \(headerKdf)."
        )
    }

    func applyKeyfilesToVolume() {
        runChangeHeader(
            newPassword: "",
            newKdf: "",
            keepKeyfiles: true,
            applySessionKeyfiles: true,
            success: "Applied the current keyfile list (Add/Remove keyfiles) to the volume header."
        )
    }

    func removeAllKeyfiles() {
        runChangeHeader(
            newPassword: "",
            newKdf: "",
            keepKeyfiles: false,
            success: "Removed all keyfiles from volume. Open with the password only."
        )
    }

    func runChangeHeader(newPassword: String, newKdf: String, keepKeyfiles: Bool, applySessionKeyfiles: Bool = false, success: String) {
        guard let unlock = currentUnlockPaths() else { return }
        let unlockKeys = rememberedSecretApplies && !headerKeyfileURLs.isEmpty
            ? headerKeyfileURLs.map(\.path)
            : unlock.keyfiles
        let text = unlock.password
        if text.isEmpty && unlockKeys.isEmpty {
            status = "Enter the current password or keyfiles above."
            return
        }
        let nextPassword = newPassword.isEmpty ? text : newPassword
        if !keepKeyfiles && nextPassword.isEmpty {
            status = "Removing all keyfiles needs a text password, or the volume cannot be opened."
            return
        }
        let pimUsed = unlock.pim
        let nextPim: Int32 = {
            if newPassword.isEmpty && (newPim.isEmpty || newPim == "0") {
                return Pim.value(pimUsed)
            }
            return Pim.value(newPim)
        }()
        let sessionKeys = unlock.keyfiles
        let sessionKeyURLs = keyfileURLs
        let backup = useBackupHeader
        withHeaderTarget { cache, picked, key in
            beginWork("Rewriting volume header…")
            DispatchQueue.global(qos: .userInitiated).async {
                let newKeys: [String]
                if !keepKeyfiles {
                    newKeys = []
                } else if applySessionKeyfiles {
                    newKeys = sessionKeys
                } else {
                    newKeys = unlockKeys
                }
                let rc = VcMobileBridge.changeHeader(
                    path: cache.path,
                    password: text,
                    pim: Pim.value(pimUsed),
                    keyfiles: unlockKeys,
                    backup: backup,
                    newPassword: newPassword,
                    newPim: nextPim,
                    newKdf: newKdf,
                    newKeyfiles: newKeys
                )
                unlock.temps.forEach { try? FileManager.default.removeItem(at: $0) }
                let result = commitHeaderToPicked(rc, cache: cache, picked: picked)
                DispatchQueue.main.async {
                    endWork()
                    if result.succeeded {
                        if !keepKeyfiles {
                            headerKeyfileURLs = []
                        } else if applySessionKeyfiles {
                            headerKeyfileURLs = sessionKeyURLs
                        } else if headerKeyfileURLs.isEmpty || lastUnlockKey != key {
                            headerKeyfileURLs = sessionKeyURLs
                        }
                        rememberUnlock(nextPassword, String(nextPim), key: key)
                        wipeUnlockForm()
                    }
                    status = headerToolStatus(rc, result, success: success, picked: picked)
                }
            }
        }
    }

    func headerToolStatus(_ rc: Int32, _ result: HeaderCommit.Result, success: String, picked: PickedContainer?) -> String {
        switch result {
        case .saved:
            return picked.map { "\(success) Saved to \($0.name)." } ?? success
        case .direct:
            return success
        case .nativeFailed:
            return headerErrorMessage(rc)
        case .notSaved(let outcome):
            return HeaderCommit.notSaved(outcome)
        }
    }

    /// #44: after a header rewrite of the app copy, save that copy over the
    /// picked file (ContainerSync: baseline check, verified write, read-back)
    /// before anything says it worked. Off the main queue. When the save
    /// fails, the app copy is wiped so nothing opens or saves the new header
    /// by accident; the next action copies the picked file in again.
    func commitHeaderToPicked(_ rc: Int32, cache: URL, picked: PickedContainer?) -> HeaderCommit.Result {
        guard rc == 0, let picked, mountedCachePath(cache.path) else {
            return HeaderCommit.result(nativeRc: rc, needsWriteBack: false, save: nil)
        }
        let phase = "Saving the new header to \(picked.name)"
        let outcome = ContainerSync.save(cache: cache, to: picked) { pct in
            VcMobileBridge.setProgress(Int32(pct), phase: phase)
        }
        if !outcome.saved { wipeFile(cache) }
        return HeaderCommit.result(nativeRc: rc, needsWriteBack: true, save: outcome)
    }

    /// Header tools act on the selected container. Mounted volumes are saved
    /// first, while still open; if any save fails the tool stops, nothing is
    /// closed, and the slot shows Save again (#44: never close unsaved). Then
    /// all slots close, the app copy is made readable (copied in again when
    /// it was wiped), and [body] gets it with its pick and container key.
    func withHeaderTarget(_ body: @escaping (_ cache: URL, _ picked: PickedContainer?, _ key: String) -> Void) {
        let key = selectedContainerKey
        let ready: () -> Void = {
            if let picked = activePicked,
               containerURL.map({ InPlaceContainer.isInPlace($0) || !InPlaceContainer.usable($0) }) ?? true {
                // Header tools read and write a full copy, never the picked file itself.
                copyPickedIntoCache(picked, copyOnly: true) {
                    guard let cache = containerURL else { return }
                    body(cache, activePicked, key)
                }
                return
            }
            guard let cache = ensureContainerURL() else {
                status = AppStorageSpace.lastError.isEmpty
                    ? "Could not read the container file. Pick it again from Files."
                    : AppStorageSpace.lastError
                return
            }
            body(cache, activePicked, key)
        }
        if mountedVolumes.isEmpty {
            ready()
            return
        }
        persistActiveMount()
        let vols = mountedVolumes
        beginWork("Saving mounted volumes…")
        DispatchQueue.global(qos: .userInitiated).async {
            var failed: [(vol: MountedVolume, outcome: ContainerSync.Outcome)] = []
            for vol in vols where shouldWriteBackMounted(vol) {
                let outcome = writeBackMountedCache(vol, flush: true, wipeCache: false)
                if !outcome.saved { failed.append((vol, outcome)) }
            }
            if failed.isEmpty {
                for vol in vols { VcMobileBridge.close(vol.handle) }
            }
            DispatchQueue.main.async {
                endWork()
                if let first = failed.first {
                    for f in failed {
                        markUnsaved(f.vol.id, note: MountReport.saveFailure([f.vol.label], outcome: f.outcome) ?? "")
                    }
                    let warn = MountReport.saveFailure(failed.map { $0.vol.label }, outcome: first.outcome) ?? ""
                    status = "\(warn) Nothing was closed and the header was not changed."
                    return
                }
                clearMountedVolumeState()
                for vol in vols {
                    if shouldWriteBackMounted(vol), vol.url != containerURL { wipeFile(vol.url) }
                    releasePickedIfUnused(vol.picked)
                }
                ready()
            }
        }
    }

    func backupVolumeHeader() {
        guard let unlock = currentUnlockPaths() else { return }
        withHeaderTarget { cache, _, _ in
            let dest = FileManager.default.temporaryDirectory.appendingPathComponent("volume-header.bak")
            let rc = VcMobileBridge.backupHeaders(
                volumePath: cache.path,
                backupPath: dest.path,
                password: unlock.password,
                pim: Pim.value(unlock.pim),
                keyfiles: unlock.keyfiles
            )
            unlock.temps.forEach { try? FileManager.default.removeItem(at: $0) }
            guard rc == 0 else {
                status = headerErrorMessage(rc)
                return
            }
            status = "Header backup ready. Save the .bak file somewhere safe, not only on this phone."
            SystemShare.present(items: [dest])
        }
    }

    func restoreVolumeHeader(_ backup: URL) {
        runRestoreHeader(
            backupPath: backup.path,
            success: "Restored volume header. Open with the password that was current when the backup was made."
        )
    }

    func restoreEmbeddedHeader() {
        runRestoreHeader(
            backupPath: "",
            success: "Restored from embedded backup header. Open with the same password, PIM, and keyfiles."
        )
    }

    private func runRestoreHeader(backupPath: String, success: String) {
        guard let unlock = currentUnlockPaths() else { return }
        withHeaderTarget { cache, picked, _ in
            beginWork("Restoring volume header…")
            DispatchQueue.global(qos: .userInitiated).async {
                let rc = VcMobileBridge.restoreHeaders(
                    volumePath: cache.path,
                    backupPath: backupPath,
                    password: unlock.password,
                    pim: Pim.value(unlock.pim),
                    keyfiles: unlock.keyfiles
                )
                unlock.temps.forEach { try? FileManager.default.removeItem(at: $0) }
                let result = commitHeaderToPicked(rc, cache: cache, picked: picked)
                DispatchQueue.main.async {
                    endWork()
                    status = headerToolStatus(rc, result, success: success, picked: picked)
                }
            }
        }
    }

    func mkdirInVolume(_ name: String) {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let handle = volumeHandle else {
            status = "Open a volume first."
            return
        }
        guard !trimmed.isEmpty else {
            status = "Name is empty."
            return
        }
        let destDir = dirPath.isEmpty ? "/" : dirPath
        beginWork("Creating folder \(trimmed)…")
        DispatchQueue.global(qos: .userInitiated).async {
            let rc = VcMobileBridge.mkdir(handle, parent: destDir, name: trimmed)
            let saveWarning = rc == 0 ? autoSaveSaveWarning(handles: [handle]) : nil
            DispatchQueue.main.async {
                endWork()
                if rc != 0 {
                    status = importErrorMessage(trimmed, rc, handle: handle)
                    return
                }
                let base = "Created folder \(trimmed)."
                status = saveWarning.map { "\(base) \($0)" } ?? base
                reloadDir()
            }
        }
    }

    func renameSelected(_ newName: String) {
        let trimmed = newName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let handle = volumeHandle else {
            status = "Open a volume first."
            return
        }
        guard let old = selectedNames.first else {
            status = "Tap a file or folder, then Rename."
            return
        }
        guard let oldPath = joinDir(dirPath, old) else {
            status = EntryName.refused
            return
        }
        let rc = VcMobileBridge.renameFile(handle, path: oldPath, newName: trimmed)
        if rc != 0 {
            status = importErrorMessage(old, rc, handle: handle)
            return
        }
        selectedNames = [trimmed]
        reloadDir()
        autoSaveThenReport(handle, base: "Renamed \(old) to \(trimmed).")
    }

    /// #55: after a change inside a volume, save it to the picked file the
    /// same way mkdir and import do. [base] is shown only once that save is
    /// done, never before; a failed save adds the unsaved warning (the slot
    /// also shows Save again).
    func autoSaveThenReport(_ handle: OpaquePointer, base: String) {
        guard let vol = mountedVolumes.first(where: { $0.handle == handle }),
              shouldWriteBackMounted(vol) else {
            status = base
            return
        }
        beginWork("Saving \(vol.label)…")
        DispatchQueue.global(qos: .userInitiated).async {
            let warning = autoSaveSaveWarning(handles: [handle])
            DispatchQueue.main.async {
                endWork()
                status = warning.map { "\(base) \($0)" } ?? base
            }
        }
    }

    func deleteSelected() {
        guard let handle = volumeHandle else {
            status = "Open a volume first."
            return
        }
        guard let name = selectedNames.first,
              let entry = entries.first(where: { $0.name == name }) else {
            status = "Tap a file or folder, then Delete."
            return
        }
        guard let path = joinDir(dirPath, entry.name) else {
            status = EntryName.refused
            return
        }
        let rc = entry.isDir ? VcMobileBridge.rmdir(handle, path: path) : VcMobileBridge.deleteFile(handle, path: path)
        if rc != 0 {
            status = entry.isDir && rc == -3 ? "Folder \(path) is not empty." : importErrorMessage(entry.name, rc, handle: handle)
            return
        }
        selectedNames.remove(name)
        reloadDir()
        autoSaveThenReport(handle, base: "Deleted \(entry.name).")
    }

    func showEntryProperties() {
        guard let name = selectedNames.first,
              let entry = entries.first(where: { $0.name == name }) else {
            status = entries.isEmpty ? "This folder is empty." : "Tap a file or folder, then Properties."
            return
        }
        let kind = entry.isDir ? "Folder" : "File"
        let size = entry.isDir ? "" : ", \(byteCount(entry.size))"
        status = "\(kind) \(entry.name)\(size), modified \(formatFatStamp(entry.dosDate, entry.dosTime)). Browsed in this app; this is not a mounted drive."
    }

    func bumpIdle() {
        idleTask?.cancel()
        guard idleMinutes > 0, volumeHandle != nil else { return }
        let mins = idleMinutes
        idleTask = Task { @MainActor in
            try? await Task.sleep(nanoseconds: UInt64(mins) * 60 * 1_000_000_000)
            guard !Task.isCancelled, volumeHandle != nil else { return }
            closeOpenVolumes("Idle timeout. Volume closed.")
        }
    }

    func applyIdleFromFields() {
        let n = Int(idleAmountText.filter(\.isNumber)) ?? 0
        idleMinutes = SessionIdle.toMinutes(amount: n, unit: idleUnit)
        bumpIdle()
    }

    func hashSelectedInVolume() {
        let files = entries.filter { selectedNames.contains($0.name) && !$0.isDir }
        guard let handle = volumeHandle, !files.isEmpty else {
            status = "Tap a file, then SHA-256 in volume."
            return
        }
        hashResult = ""
        let dir = dirPath
        beginWork("Hashing \(files.count) file(s) inside the volume…")
        DispatchQueue.global(qos: .userInitiated).async {
            var lines: [String] = []
            for (index, entry) in files.enumerated() {
                let pct = Int32((index * 100) / files.count)
                VcMobileBridge.setProgress(pct, phase: "Hashing \(index + 1) of \(files.count): \(entry.name)")
                // #35: fixed folder, random name; wiped on every exit below.
                let dest = FileManager.default.temporaryDirectory.appendingPathComponent("hash-\(UUID().uuidString)")
                defer { wipeFile(dest) }
                guard let volumePath = EntryName.join(dir, entry.name) else {
                    lines.append("\(entry.name): refused (unsafe name)")
                    continue
                }
                let rc = VcMobileBridge.exportFile(handle, name: volumePath, dest: dest.path)
                if rc != 0 {
                    lines.append("\(entry.name): hash failed")
                    VcMobileBridge.setProgress(Int32(((index + 1) * 100) / files.count), phase: "Hash failed: \(entry.name)")
                    continue
                }
                if let hex = sha256Streaming(dest, index: index, totalFiles: files.count, name: entry.name) {
                    lines.append("\(entry.name): \(hex)")
                    VcMobileBridge.setProgress(Int32(((index + 1) * 100) / files.count), phase: "Hashed \(entry.name)")
                } else {
                    lines.append("\(entry.name): hash failed")
                }
            }
            DispatchQueue.main.async {
                let summary = "SHA-256 in volume (temp wiped): " + lines.joined(separator: " · ")
                hashResult = summary
                endWork()
                status = summary
            }
        }
    }

    func wipeFreeSpace() {
        guard let handle = volumeHandle else {
            status = "Open a volume first."
            return
        }
        beginWork("Wiping free space…")
        DispatchQueue.global(qos: .userInitiated).async {
            let rc = VcMobileBridge.wipeFreeSpace(handle)
            let saveWarning = rc == 0 ? autoSaveSaveWarning(handles: [handle]) : nil
            DispatchQueue.main.async {
                endWork()
                if rc != 0 {
                    if VcMobileBridge.protectionTriggered(handle) {
                        status = "Hidden volume protection triggered. The outer volume is now write-protected until you dismount. (code -10)"
                    } else {
                        status = "Could not wipe free space (code \(rc)). Read-only volumes refuse this."
                    }
                } else {
                    let base = "Wiped unused FAT clusters. Deleted file contents in free space are overwritten."
                    status = saveWarning.map { "\(base) \($0)" } ?? base
                    reloadDir()
                }
            }
        }
    }

    func formatFatStamp(_ date: UInt16, _ time: UInt16) -> String {
        if date == 0 { return "unknown" }
        let year = 1980 + Int(date >> 9)
        let month = Int((date >> 5) & 0xF)
        let day = Int(date & 0x1F)
        let hour = Int(time >> 11)
        let min = Int((time >> 5) & 0x3F)
        return String(format: "%04d-%02d-%02d %02d:%02d UTC", year, month, day, hour, min)
    }

    func showVolumeProperties() {
        guard let handle = volumeHandle else {
            status = "Open the volume first for Volume properties."
            return
        }
        status = VcMobileBridge.volumeInfo(handle) ?? "Could not read volume properties."
    }

    func alreadyHasKeyfile(_ url: URL, in list: [URL]) -> Bool {
        let path = url.standardizedFileURL.path
        if list.contains(where: { $0.standardizedFileURL.path == path }) {
            return true
        }
        guard let incoming = try? Data(contentsOf: url, options: [.mappedIfSafe]) else {
            return list.contains(url)
        }
        let cap = incoming.prefix(1024 * 1024)
        return list.contains { existing in
            guard let have = try? Data(contentsOf: existing, options: [.mappedIfSafe]) else {
                return false
            }
            return have.prefix(1024 * 1024) == cap
        }
    }

    func generateKeyfile(nested: Bool) {
        let n = min(max(Int(keyfileGenCount.filter(\.isNumber)) ?? 1, 1), 8)
        let base = keyfileGenName.trimmingCharacters(in: .whitespacesAndNewlines)
        let pattern = base.isEmpty ? "keyfile.bin" : base
        var urls: [URL] = []
        var skipped: [String] = []
        var current = nested ? hiddenKeyfileURLs : keyfileURLs
        for i in 1...n {
            let name: String
            if n == 1 {
                name = pattern
            } else {
                let dot = pattern.lastIndex(of: ".")
                let stem = dot.map { String(pattern[..<$0]) } ?? pattern
                let ext = dot.map { String(pattern[$0...]) } ?? ""
                name = "\(stem)-\(i)\(ext)"
            }
            let dest = FileManager.default.temporaryDirectory.appendingPathComponent(name)
            if alreadyHasKeyfile(dest, in: current) {
                skipped.append(name)
                continue
            }
            let rc = VcMobileBridge.generateKeyfile(path: dest.path)
            guard rc == 0 else {
                status = "Keyfile generator failed."
                return
            }
            urls.append(dest)
            current.append(dest)
        }
        if urls.isEmpty && !skipped.isEmpty {
            status =
                "Already in this session: \(skipped.joined(separator: ", ")). Remove it first, or change the name to generate another. VeraCrypt mixes every listed keyfile — the same file twice is a different mix."
            return
        }
        if nested {
            hiddenKeyfileURLs.append(contentsOf: urls)
        } else {
            keyfileURLs.append(contentsOf: urls)
        }
        status = if urls.count == 1 {
            "Generated and added \(urls[0].lastPathComponent). Save a copy. Any extension is fine."
        } else if urls.isEmpty {
            "Keyfile generator failed."
        } else {
            "Generated \(urls.count) keyfiles and added them. Save copies. Any extension is fine."
        }
        if urls.count == 1 {
            SystemShare.present(items: urls)
        } else if urls.count > 1 {
            SystemShare.present(items: urls)
        }
    }

    func runBenchmark() {
        beginWork("Running encryption benchmark…")
        DispatchQueue.global(qos: .userInitiated).async {
            let result = VcMobileBridge.benchmark()
            DispatchQueue.main.async {
                endWork()
                status = result
            }
        }
    }

    func runTestVectors() {
        beginWork("Running known-answer test vectors…")
        DispatchQueue.global(qos: .userInitiated).async {
            let rc = VcMobileBridge.autoTest()
            DispatchQueue.main.async {
                endWork()
                status = rc == 0
                    ? "Test vectors passed. AES, Serpent, Twofish, Camellia, Kuznyechik, and XTS match the VeraCrypt known-answer tests. CRC-32 self-test passed. Argon2id self-test passed."
                    : "Test vectors failed."
            }
        }
    }

    func copyScopedFile(_ url: URL) -> URL? {
        AppStorageSpace.lastError = ""
        let accessed = url.startAccessingSecurityScopedResource()
        defer {
            if accessed { url.stopAccessingSecurityScopedResource() }
        }
        let payload = AppStorageSpace.fileSize(url)
        if let shortage = AppStorageSpace.shortageMessage(payload: payload) {
            AppStorageSpace.lastError = shortage
            return nil
        }
        if url.isFileURL, FileManager.default.isReadableFile(atPath: url.path) {
            let dest = FileManager.default.temporaryDirectory
                .appendingPathComponent("vc-in-\(UUID().uuidString)-\(url.lastPathComponent)")
            do {
                try? FileManager.default.removeItem(at: dest)
                try FileManager.default.copyItem(at: url, to: dest)
                return dest
            } catch {
                if let shortage = AppStorageSpace.shortageMessage(payload: payload) {
                    AppStorageSpace.lastError = shortage
                    return nil
                }
                return url
            }
        }
        let dest = FileManager.default.temporaryDirectory
            .appendingPathComponent("vc-in-\(UUID().uuidString)-\(url.lastPathComponent)")
        do {
            try? FileManager.default.removeItem(at: dest)
            try FileManager.default.copyItem(at: url, to: dest)
            return dest
        } catch {
            AppStorageSpace.lastError = AppStorageSpace.shortageMessage(payload: payload)
                ?? AppStorageSpace.unreadable
            return nil
        }
    }

    static let disguiseNames = [
        "volume.hc",
        "photo.jpg",
        "image.png",
        "clip.mp4",
        "notes.pdf",
        "model.safetensors",
        "adapter.lora",
        "weights.bin"
    ]

    static func sanitizeDisguiseName(_ raw: String) -> String {
        var name = raw.trimmingCharacters(in: .whitespacesAndNewlines)
            .replacingOccurrences(of: "/", with: "_")
            .replacingOccurrences(of: "\\", with: "_")
        if let slash = name.lastIndex(of: "/") {
            name = String(name[name.index(after: slash)...])
        }
        if name.isEmpty || name == "." || name == ".." { return "volume.hc" }
        if name.lowercased().hasSuffix(".vcpw") {
            name = String(name.dropLast(5))
        }
        if name.isEmpty { return "volume.hc" }
        return String(name.prefix(120))
    }

    func byteCount(_ size: UInt64) -> String {
        let formatter = ByteCountFormatter()
        formatter.countStyle = .file
        return formatter.string(fromByteCount: Int64(size))
    }

    func resetLaunchState() {
        closeVolume()
        containerURL = nil
        password = ""
        pim = "0"
        useTextPassword = true
        keyfileURLs = []
        headerKeyfileURLs = []
        keyfileGenName = "keyfile.bin"
        keyfileGenCount = "1"
        status = "Offline. Choose a VeraCrypt container, or share an encrypted file as-is."
        entries = []
        incomingFile = nil
        dirPath = ""
        listTruncated = false
        lastPlain.forEach { wipeFile($0) } // #40: never drop the list without wiping
        lastPlain = []
        selectedNames = []
        createCipher = VcMobileBridge.defaultCipher
        createKdf = VcMobileBridge.defaultKdf
        createSizeAmount = "16"
        createSizeUnit = .mib
        createFilesystem = "FAT"
        createHiddenSizeAmount = "4"
        createHiddenSizeUnit = .mib
        createPassword = ""
        createPim = "0"
        createHidden = false
        createHiddenPassword = ""
        createHiddenPim = "0"
        createFileName = "volume.hc"
        createFullFormat = false
        entropyPercent = 0
        entropyMarks = []
        VcMobileBridge.resetEntropy()
        newPassword = ""
        newPim = "0"
        headerKdf = "(keep current)"
        hiddenProtectPassword = ""
        hiddenProtectPim = "0"
        namePromptValue = ""
        basketURLs = []
        basketHashes = [:]
        hiddenKeyfileURLs = []
        selectedTab = 0
        holdLock = false
        clearMountOptions()
        wipeSessionFiles()
        forgetUnlock()
        endWork()
    }

    #if DEBUG
    /// Test controls (#16). Compiled into Debug only; Release has none.
    func installTestingHooks() {
        let testing = VcPortTesting.shared
        testing.status = { status }
        testing.createPassword = { createPassword }
        testing.volumePassword = { password }
        testing.createPim = { createPim }
        testing.volumePim = { pim }
        testing.hiddenCreatePassword = { createHiddenPassword }
        testing.basketEmpty = { basketURLs.isEmpty }
        testing.entryNames = { entries.map(\.name) }
        testing.listErrorText = { listErrorMessage($0) }
        testing.importErrorText = { importErrorMessage($0, $1) }
        testing.extractErrorText = { extractErrorMessage($0, $1) }
        testing.volumeInfo = {
            guard let handle = volumeHandle else { return nil }
            return VcMobileBridge.volumeInfo(handle)
        }
        testing.keyfileURLs = { keyfileURLs }
        testing.containerName = { containerName ?? "" }
        testing.selectTab = { selectedTab = $0 }
        testing.setCreateCipher = { createCipher = $0 }
        testing.setCreateKdf = { createKdf = $0 }
        testing.setCreatePim = { createPim = $0 }
        testing.setCreateFilename = { createFileName = $0 }
        testing.setCreateFullFormat = { createFullFormat = $0 }
        testing.setCreateSize = { createSizeAmount = $0 }
        testing.setCreateHidden = { createHidden = $0 }
        testing.setCreateHiddenPim = { createHiddenPim = $0 }
        testing.setCreateHiddenSize = { createHiddenSizeAmount = $0 }
        testing.setVolumePassword = { password = $0 }
        testing.setVolumePim = { pim = $0 }
        testing.setProtectHidden = { protectHidden = $0 }
        testing.setHiddenProtectPassword = { hiddenProtectPassword = $0 }
        testing.setHiddenProtectPim = { hiddenProtectPim = $0 }
        testing.setUseBackupHeader = { useBackupHeader = $0 }
        testing.setReadOnly = { readOnlyOpen = $0 }
        testing.setNewPassword = { newPassword = $0 }
        testing.setNewPim = { newPim = $0 }
        testing.setHeaderKdf = { headerKdf = $0 }
        testing.setKeyfileGenName = { keyfileGenName = $0 }
        testing.fillEntropy = {
            var i = 0
            while VcMobileBridge.entropyPercent() < 100 && i < 2000 {
                var bytes = Data(count: 64)
                bytes.withUnsafeMutableBytes { buf in
                    guard let base = buf.baseAddress else { return }
                    arc4random_buf(base, 64)
                }
                VcMobileBridge.addEntropy(bytes)
                i += 1
            }
            entropyPercent = Int(VcMobileBridge.entropyPercent())
        }
        testing.generateCreatePassword = {
            if let generated = VcMobileBridge.generatePassword() {
                createPassword = generated
                status = PasswordEntropy.label(generated) + " Generated a 64-character password in memory. Copy once if you need it elsewhere. It is not saved."
            }
        }
        testing.copyOnce = {
            guard !createPassword.isEmpty else { return }
            SensitivePaste.copyOnce(createPassword)
            status = "Copied once. Clipboard expires in 30 seconds and stays off iCloud clipboard."
        }
        testing.generateNestedPassword = {
            if let generated = VcMobileBridge.generatePassword() {
                createHiddenPassword = generated
                status = PasswordEntropy.label(generated) + " Nested password generated in memory. Copy once if you need it elsewhere. It is not saved."
            }
        }
        testing.copyNestedOnce = {
            guard !createHiddenPassword.isEmpty else { return }
            SensitivePaste.copyOnce(createHiddenPassword)
            status = "Copied nested password once. Clipboard expires in 30 seconds and stays off iCloud clipboard."
        }
        testing.generateKeyfile = { generateKeyfile(nested: false) }
        testing.generateToolsKeyfile = { generateKeyfile(nested: false) }
        testing.createVolume = { createVolume() }
        testing.openVolume = { openVolume() }
        testing.lockSession = { lockSession() }
        testing.showVolumeProperties = { showVolumeProperties() }
        testing.runTestVectors = { runTestVectors() }
        testing.showMemtagStatus = { status = VcMobileBridge.memtagStatusText() }
        testing.backupHeader = { backupVolumeHeader() }
        testing.changePassword = { changeVolumePassword() }
        testing.setKdf = { setHeaderKdf() }
        testing.applyKeyfiles = { applyKeyfilesToVolume() }
        testing.removeAllKeyfiles = { removeAllKeyfiles() }
        testing.restoreEmbedded = { restoreEmbeddedHeader() }
        testing.wipeFreeSpace = { wipeFreeSpace() }
        testing.mkdir = { mkdirInVolume($0) }
        testing.addBasketFiles = { urls in
            for url in urls where !basketURLs.contains(url) {
                basketURLs.append(url)
            }
            status = "Basket: \(basketSummary(basketURLs)). SHA-256 runs in this session only."
            selectedTab = 1
            DispatchQueue.global(qos: .utility).async {
                var extra: [String: String] = [:]
                for url in urls {
                    if let hex = sha256File(url) {
                        extra[url.path] = hex
                    }
                }
                DispatchQueue.main.async {
                    basketHashes.merge(extra) { _, new in new }
                }
            }
        }
        testing.finishCreateSave = { dest in
            guard let src = pendingCreateURL ?? containerURL else { return false }
            let fm = FileManager.default
            try? fm.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            try? fm.removeItem(at: dest)
            do {
                try fm.copyItem(at: src, to: dest)
            } catch {
                return false
            }
            incomingFile = nil
            wipeCreateSecrets(
                statusMessage: "Saved \(dest.lastPathComponent). Session cleared. Choose a volume, then Open."
            )
            return fm.fileExists(atPath: dest.path)
        }
        testing.selectContainer = { url in
            incomingFile = nil
            containerURL = url
            status = "Selected \(url.lastPathComponent). Open volume to browse folders here."
            selectedTab = 0
        }
        testing.clearKeyfiles = {
            keyfileURLs = []
            hiddenKeyfileURLs = []
        }
        testing.addKeyfiles = { urls in
            for url in urls where !alreadyHasKeyfile(url, in: keyfileURLs) {
                keyfileURLs.append(url)
            }
        }
        testing.importFiles = { urls in
            guard let handle = volumeHandle else { return }
            beginWork("Copying from device…")
            let destDir = dirPath.isEmpty ? "/" : dirPath
            DispatchQueue.global(qos: .userInitiated).async {
                for url in urls {
                    _ = VcMobileBridge.importFile(
                        handle,
                        destDir: destDir,
                        src: url.path,
                        destName: url.lastPathComponent
                    )
                }
                DispatchQueue.main.async {
                    endWork()
                    reloadDir(quiet: true)
                    persistActiveMount()
                }
            }
        }
        testing.exportNamed = { name, dest in
            guard let handle = volumeHandle else { return false }
            guard let rel = joinDir(dirPath, name) else { return false }
            try? FileManager.default.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            try? FileManager.default.removeItem(at: dest)
            return VcMobileBridge.exportFile(handle, name: rel, dest: dest.path) == 0
        }
        // Same paths as the folder row, Up and the path bar (#78).
        testing.openDir = { name in openFolder(name) }
        testing.goParent = { navigate(to: parentDir(dirPath)) }
        testing.goToPath = { navigate(to: $0) }
        testing.dirPath = { dirPath }
        testing.selectedNames = { selectedNames }
        testing.transferNamed = { names, destLabel, move in
            persistActiveMount()
            let dest = mountedVolumes.first { vol in
                vol.url.lastPathComponent.compare(destLabel, options: .caseInsensitive) == .orderedSame
                    || vol.label.compare(destLabel, options: .caseInsensitive) == .orderedSame
            }
            guard let dest else { return false }
            let src = mountedVolumes.first { vol in
                vol.handle != dest.handle && vol.entries.contains { names.contains($0.name) && !$0.isDir }
            } ?? mountedVolumes.first { $0.handle != dest.handle }
            guard let src, src.handle != dest.handle else { return false }
            if let srcIndex = mountedVolumes.firstIndex(where: { $0.handle == src.handle }) {
                persistActiveMount()
                selectMount(srcIndex)
            }
            var files = src.entries.filter { names.contains($0.name) && !$0.isDir }
            if files.isEmpty {
                files = entries.filter { names.contains($0.name) && !$0.isDir }
            }
            guard !files.isEmpty else { return false }
            selectedNames = names
            transferBetweenVolumes(entries: files, dest: dest, move: move)
            return true
        }
        testing.lastTransferReport = { lastTransferReport }
        testing.filesAppSeesVolume = { mountedVolumeAppearsInFilesApp() }
        testing.restoreHeader = { bak in
            restoreVolumeHeader(bak)
        }
        testing.copyHeaderBackup = { dest in
            let src = FileManager.default.temporaryDirectory.appendingPathComponent("volume-header.bak")
            guard FileManager.default.fileExists(atPath: src.path) else { return false }
            try? FileManager.default.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            try? FileManager.default.removeItem(at: dest)
            do {
                try FileManager.default.copyItem(at: src, to: dest)
                return true
            } catch {
                return false
            }
        }
        testing.homeLeave = { dismountOnLeave() }
        testing.selectMountSlot = { selectMount($0) }
        testing.openMountedSlot = {
            selectedTab = 2
            showOpenAnother = true
        }
        testing.selectNames = { selectedNames = $0 }
        testing.shareSelected = { shareVaultFiles(entries.filter { selectedNames.contains($0.name) }) }
        testing.lastPlainPaths = { lastPlain }
        testing.startPreview = { startInAppPreview() }
        testing.previewName = { previewItem?.name }
        testing.otgDiskEnabled = { FossConfig.enableOtgDisk }
        testing.fireIdleTimeout = {
            idleTask?.cancel()
            closeOpenVolumes("Idle timeout. Volume closed.")
        }
        testing.hashSelected = { name in
            selectedNames = [name]
            hashSelectedInVolume()
        }
        testing.pimEstimate = { PimEstimator.describe(kdf: createKdf, pimText: pim) }
        testing.panicWipe = { panicWipe() }
        testing.volumeOpen = { volumeHandle != nil }
        testing.busy = { busy }
        // Bundle 1 (#44 #55 #64): pick through Files, receive a file, edit.
        testing.pickContainer = { url in
            ingestPickedContainer(url)
            selectedTab = 0
        }
        testing.receiveFile = { url in
            ingestPickedContainer(
                url,
                selectedStatus: "Received \(url.lastPathComponent). Any extension can be a volume. Open with the correct password, PIM, and keyfiles."
            )
            incomingFile = url
        }
        testing.containerCachePath = { containerURL?.path }
        testing.mountedCount = { mountedVolumes.count }
        testing.renameSelected = { renameSelected($0) }
        testing.deleteSelected = { deleteSelected() }
        testing.ready = true
    }
    #endif

}

private struct WorkOverlay: View {
    let title: String
    let percent: Int
    var jobs: [TransferJob] = []
    var eta: String = ""
    var onCancel: () -> Void = {}

    var shown: String {
        title.isEmpty ? "On this phone" : title
    }

    var body: some View {
        ZStack {
            Color.black.opacity(0.38)
                .ignoresSafeArea()
            VStack(spacing: 16) {
                Text("This step")
                    .font(.caption.weight(.medium))
                    .foregroundStyle(.secondary)
                Text(shown)
                    .font(.title3.weight(.semibold))
                    .multilineTextAlignment(.center)
                WorkMeter(percent: percent)
                if percent >= 0 {
                    ProgressView(value: Double(min(max(percent, 0), 100)), total: 100)
                        .tint(Color(red: 10 / 255, green: 108 / 255, blue: 206 / 255))
                        .animation(.easeInOut(duration: 0.18), value: percent)
                    Text("\(percent)%")
                        .font(.system(size: 44, weight: .semibold, design: .rounded))
                        .monospacedDigit()
                } else {
                    Text("This step has no percent. The cells move until it finishes.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .multilineTextAlignment(.center)
                }
                Text("Nothing runs out of sight.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                if !jobs.isEmpty {
                    if !eta.isEmpty {
                        Text(eta)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    VStack(alignment: .leading, spacing: 4) {
                        ForEach(jobs) { job in
                            Text("\(job.name) — \(job.state.label)")
                                .font(.caption)
                                .frame(maxWidth: .infinity, alignment: .leading)
                        }
                    }
                    .frame(maxHeight: 140)
                    .portTag("transfer_queue")
                    if jobs.contains(where: { $0.state == .waiting || $0.state == .running }) {
                        Button("Cancel queue", action: onCancel)
                            .portTag("transfer_queue_cancel")
                    }
                }
            }
            .padding(28)
            .frame(maxWidth: 340)
            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 20, style: .continuous))
        }
        .allowsHitTesting(true)
        .transition(.opacity)
    }
}

private struct WorkMeter: View {
    let percent: Int

    var body: some View {
        if percent >= 0 {
            meter { i in Double(percent) / 12.5 > Double(i) }
        } else {
            TimelineView(.periodic(from: .now, by: 0.12)) { context in
                let tick = Int(context.date.timeIntervalSinceReferenceDate * 8) % 8
                meter { i in i == tick }
            }
        }
    }

    func meter(on: (Int) -> Bool) -> some View {
        let lit = (0..<8).map(on)
        return HStack(spacing: 6) {
            ForEach(0..<8, id: \.self) { i in
                RoundedRectangle(cornerRadius: 3, style: .continuous)
                    .fill(lit[i]
                        ? Color(red: 10 / 255, green: 108 / 255, blue: 206 / 255)
                        : Color.secondary.opacity(0.22))
                    .frame(height: 10)
            }
        }
    }
}

extension View {
    /// OTP content-type is the supported way to skip iOS Keychain / AutoFill save.
    func neverSaveHistory() -> some View {
        self
            .textContentType(.oneTimeCode)
            .privacySensitive(true)
            .autocorrectionDisabled()
            .textInputAutocapitalization(.never)
    }
}

#Preview {
    ContentView()
}
