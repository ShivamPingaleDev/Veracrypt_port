import SwiftUI

/// Open form. Same options as Android. Whole-disk USB is not on iPhone.
extension ContentView {
    @ViewBuilder
    func openVolumeForm(mountedSlot: Bool) -> some View {
        Group {
            Section {
                Text("Stay offline. A compelled password still wins. Not unbreakable.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Button("Choose container") {
                    holdLock = true
                    importerPresented = true
                }
                Text("USB/OTG: pick a file on the stick in Files, then Open. See OTG Master. Whole-disk Open is not on iPhone.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Text(InPlaceContainer.hint)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                if let url = containerURL {
                    Text("Selected: \(containerName ?? url.lastPathComponent)")
                    if InPlaceContainer.isInPlace(url) {
                        Text("Read-only from its own file, without a copy.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    } else if isTemporaryContainer(url) {
                        Text("On this phone until you save it to Files.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    } else {
                        Text(url.path)
                            .font(.caption2)
                            .foregroundStyle(.secondary)
                    }
                } else {
                    Text("No file selected")
                }
                Button("Share encrypted file…") { shareEncImporterPresented = true }
                if containerURL != nil {
                    Button("Share this encrypted file") {
                        if let file = containerFileToShare { SystemShare.present(items: [file]) }
                    }
                }
            }
            if !mountedSlot {
                inFrontSection
            }
            Section("Volume password") {
                Toggle("Password", isOn: $useTextPassword)
                if useTextPassword {
                    passwordAndPim(
                        password: $password,
                        passwordPrompt: "Password",
                        passwordTag: "volume_password",
                        pim: $pim,
                        pimPrompt: "PIM (0 = default)",
                        pimTag: "volume_pim"
                    )
                } else {
                    TextField("PIM (0 = default)", text: $pim)
                        .keyboardType(.numberPad)
                        .portTag("volume_pim")
                    pimRangeNote(pim)
                }
                keyfileRows
                Text("Mount options")
                    .font(.headline)
                Toggle("Use backup header", isOn: $useBackupHeader)
                    .portTag("use_backup_header")
                Toggle("Read-only", isOn: $readOnlyOpen)
                    .portTag("read_only")
                Toggle("TrueCrypt Mode", isOn: $trueCryptMode)
                    .portTag("truecrypt_mode")
                Toggle("Protect hidden volume against damage caused by writing to outer volume", isOn: $protectHidden)
                    .portTag("protect_hidden")
                if protectHidden {
                    passwordAndPim(
                        password: $hiddenProtectPassword,
                        passwordPrompt: "Password to hidden volume",
                        passwordTag: "hidden_protect_password",
                        pim: $hiddenProtectPim,
                        pimPrompt: "Hidden volume PIM (0 = default)",
                        pimTag: "hidden_protect_pim"
                    )
                }
                Text("Idle dismount")
                    .font(.headline)
                HStack {
                    TextField("Idle", text: Binding(
                        get: { idleAmountText },
                        set: {
                            idleAmountText = $0.filter(\.isNumber)
                            if idleAmountText.count > 4 { idleAmountText = String(idleAmountText.prefix(4)) }
                            applyIdleFromFields()
                        }
                    ))
                        .keyboardType(.numberPad)
                        .portTag("idle_amount")
                    Picker("Unit", selection: Binding(
                        get: { idleUnit },
                        set: {
                            idleUnit = $0
                            applyIdleFromFields()
                        }
                    )) {
                        ForEach(IdleUnit.allCases, id: \.self) { Text($0.rawValue).tag($0) }
                    }
                    .portTag("idle_unit")
                }
                Text("0 = Off. Home and screen lock already close. Idle is for walking away with the app still in front.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Button("Open volume") {
                    showOpenAnother = false
                    persistActiveMount()
                    openVolume()
                }
                .portTag("open_volume")
                if mountedSlot {
                    Button("Cancel") { showOpenAnother = false }
                        .portTag("mounted_open_cancel")
                }
            }
        }
        .portTag("open_volume_form")
    }

    @ViewBuilder
    var volumeTab: some View {
        Form {
            statusSection
            incomingSection
            openVolumeForm(mountedSlot: false)
        }
    }

}
