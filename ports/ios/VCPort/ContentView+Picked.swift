import SwiftUI

/// Containers picked in Files, including files on a USB drive (FAT, exFAT,
/// APFS). iOS has no raw USB disk access, so a container file is the unit:
/// it is copied into app storage, mounted from there, and saved back by
/// ContainerSync. Nothing about the pick is written to disk.
extension ContentView {
    /// Release the previous pick unless a mounted slot still saves to it.
    func replacePickedContainer(_ next: PickedContainer?) {
        if pickedContainer !== next { InPlaceContainer.release() }
        if let old = pickedContainer, old !== next,
           !mountedVolumes.contains(where: { $0.picked === old }) {
            old.forget()
        }
        pickedContainer = next
    }

    /// The pick behind containerURL, or nil when containerURL came from
    /// somewhere else (Create, a test, an app-owned file). Never save a
    /// pick's bytes from a container it was not copied into.
    var activePicked: PickedContainer? {
        guard let picked = pickedContainer else { return nil }
        guard let url = containerURL else { return picked }
        return url == picked.cacheURL ? picked : nil
    }

    /// Release a dismounted slot's pick unless it is still selected or mounted.
    func releasePickedIfUnused(_ picked: PickedContainer?) {
        guard let picked, picked !== pickedContainer,
              !mountedVolumes.contains(where: { $0.picked === picked }) else { return }
        picked.forget()
    }

    /// The selected container's file name, also when it has no copy.
    var containerName: String? {
        guard let url = containerURL else { return nil }
        return InPlaceContainer.isInPlace(url) ? (activePicked?.name ?? "container") : url.lastPathComponent
    }

    /// The encrypted file to share: the copy, or the picked file when there is none.
    var containerFileToShare: URL? {
        InPlaceContainer.isInPlace(containerURL) ? activePicked?.reachableSource() : containerURL
    }

    func tooBigToCopy(_ picked: PickedContainer) -> Bool {
        guard let source = picked.reachableSource() else { return false }
        return AppStorageSpace.shortageMessage(payload: AppStorageSpace.fileSize(source)) != nil
    }

    /// Get the picked file ready to open. With Read-only ticked, or when it
    /// does not fit in app storage, it is read where it is; otherwise, or for
    /// a tool that writes to it (`copyOnly`), it is copied in.
    func copyPickedIntoCache(
        _ picked: PickedContainer,
        selectedStatus: String? = nil,
        copyOnly: Bool = false,
        then next: (() -> Void)? = nil
    ) {
        InPlaceContainer.release()
        let tooBig = tooBigToCopy(picked)
        guard !copyOnly, tooBig || readOnlyOpen, let source = picked.reachableSource() else {
            copyIntoAppStorage(picked, selectedStatus: selectedStatus, copyOnly: copyOnly, then: next)
            return
        }
        beginWork("Opening \(picked.name)…")
        DispatchQueue.global(qos: .userInitiated).async {
            let direct = InPlaceContainer.open(source)
            DispatchQueue.main.async {
                endWork()
                guard pickedContainer === picked else {
                    // Picked again, reset, or Panic meanwhile.
                    if let direct { InPlaceContainer.drop(direct) }
                    return
                }
                guard let direct else {
                    copyIntoAppStorage(picked, selectedStatus: selectedStatus, then: next)
                    return
                }
                InPlaceContainer.select(direct)
                picked.cacheURL = direct
                containerURL = direct
                status = InPlaceContainer.selected(picked.name, tooBig: tooBig)
                next?()
            }
        }
    }

    /// Copy the picked file into app storage on a background queue with
    /// progress. A multi-GB container on a USB drive takes minutes.
    private func copyIntoAppStorage(
        _ picked: PickedContainer,
        selectedStatus: String? = nil,
        copyOnly: Bool = false,
        then next: (() -> Void)? = nil
    ) {
        AppStorageSpace.lastError = ""
        guard let source = picked.reachableSource() else {
            status = ContainerSync.CopyInError.notReachable.message
            return
        }
        if let shortage = AppStorageSpace.shortageMessage(payload: AppStorageSpace.fileSize(source)) {
            AppStorageSpace.lastError = shortage
            status = copyOnly ? "This tool needs a full copy of the container. \(shortage)" : shortage
            return
        }
        let dest = FileManager.default.temporaryDirectory
            .appendingPathComponent("vc-in-\(UUID().uuidString)-\(picked.name)")
        beginWork("Copying \(picked.name) into app storage…")
        let phase = "Copying \(picked.name)"
        DispatchQueue.global(qos: .userInitiated).async {
            let result = ContainerSync.copyIn(picked, to: dest) { pct in
                VcMobileBridge.setProgress(Int32(pct), phase: phase)
            }
            DispatchQueue.main.async {
                endWork()
                guard pickedContainer === picked else {
                    // Picked again, reset, or Panic while copying.
                    wipeFile(dest)
                    return
                }
                switch result {
                case .success:
                    picked.cacheURL = dest
                    containerURL = dest
                    status = selectedStatus ?? "Selected \(picked.name)"
                    next?()
                case .failure(let err):
                    wipeFile(dest)
                    containerURL = nil
                    status = err.message
                }
            }
        }
    }
}
