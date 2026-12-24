package dev.shivampingale.vcport

import android.net.Uri
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/*
 * Test-only controls for instrumented UI tests (#16). These used to be
 * public methods of MainActivity and shipped in the release DEX. They now
 * compile only into the androidTest APK, as extension functions that reach
 * MainActivity's `internal` state (same Gradle module). Release builds have
 * no testing* methods; ports/scripts/check-release-test-hooks.sh enforces it.
 */

/** Skip SAF pickers on the emulator. Ignored (stays false) in release builds. */
var MainActivity.testingSkipSystemPickers: Boolean
    get() = skipSystemPickersForTests
    set(value) {
        skipSystemPickersForTests = value
    }

/** Instrumented tests add basket files without the system picker. */
fun MainActivity.testingCreatePassword(): String = createPasswordState.value

fun MainActivity.testingCreateHiddenPassword(): String = createHiddenPasswordState.value

fun MainActivity.testingAddBasketFiles(files: List<File>) {
    val uris = files.map { Uri.fromFile(it) }
    runOnUiThread {
        basketUrisState.value = basketUrisState.value + uris
        val extra = uris.associate { uri ->
            uri.toString() to (BasketHash.sha256(this, uri) ?: "")
        }
        basketHashesState.value = basketHashesState.value + extra
        tabState.intValue = 1
    }
}

fun MainActivity.testingFinishCreateSave(dest: File): Boolean {
    val srcPath = pendingCreatedPathState.value.ifEmpty { pathState.value }
    val src = File(srcPath)
    if (!src.isFile) return false
    dest.parentFile?.mkdirs()
    src.inputStream().use { input ->
        dest.outputStream().use { out ->
            input.copyTo(out)
            out.flush()
            out.fd.sync()
        }
    }
    if (!dest.isFile || dest.length() != src.length()) return false
    runOnUiThread {
        incomingState.value = null
        wipeCreateSecrets(
            "Saved ${dest.name}. Session cleared. Choose a volume, then Open."
        )
    }
    return true
}

/**
 * Emulator has no USB Host. Instrumented UI tests inject a disk image so
 * the Volume tab can show a partition button and Open `/vcport-otg-dev/N`.
 */
fun MainActivity.testingInjectFakeUsb(disk: File, byteOffset: Long, byteLength: Long, label: String) {
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            pendingOtgScsi?.close()
            pendingOtgScsi = null
            pendingOtgFile = disk
            otgCandidatesState.value = listOf(OtgCandidate(label, byteOffset, byteLength))
            pathState.value = ""
            containerUriState.value = null
            containerLabelState.value = ""
            statusState.value =
                "Simulated USB disk. Pick a partition, then type the password and Open volume. Nothing auto-mounted."
            tabState.intValue = 0
        } finally {
            done.countDown()
        }
    }
    done.await(5, TimeUnit.SECONDS)
}

/**
 * Emulator has no USB host device, so the select prompt cannot list a real
 * [UsbDevice]. This only opens the prompt. It does not request permission
 * and it does not mount.
 */
fun MainActivity.testingPreviewUsbSelect(label: String) {
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            usbPreviewLabelState.value = label
            usbListedPreviewState.value = ""
            usbPromptDevicesState.value = emptyList()
            usbPromptOpenState.value = true
            tabState.intValue = 0
            statusState.value =
                "Select a USB device. Grant permission and it shows up under USB devices. Nothing auto-mounts."
        } finally {
            done.countDown()
        }
    }
    done.await(5, TimeUnit.SECONDS)
}

/** Test stand-in for the system USB allow button. Still does not mount. */
fun MainActivity.testingFinishUsbPermission() {
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            usbPromptOpenState.value = false
            usbListedPreviewState.value = usbPreviewLabelState.value
            statusState.value =
                "USB device listed. Nothing auto-mounted."
        } finally {
            done.countDown()
        }
    }
    done.await(5, TimeUnit.SECONDS)
}

fun MainActivity.testingSelectContainer(file: File) {
    runOnUiThread {
        pathState.value = file.absolutePath
        containerUriState.value = Uri.fromFile(file)
        containerLabelState.value = file.name
        incomingState.value = null
        statusState.value = "Selected ${file.name}. Open volume to browse folders here."
        tabState.intValue = 0
    }
}

fun MainActivity.testingClearKeyfiles() {
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            keyfileUrisState.value = emptyList()
            hiddenKeyfileUrisState.value = emptyList()
        } finally {
            done.countDown()
        }
    }
    done.await(5, TimeUnit.SECONDS)
}

fun MainActivity.testingAddKeyfiles(files: List<File>) {
    val uris = files.map { Uri.fromFile(it) }
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            keyfileUrisState.value = keyfileUrisState.value + uris
        } finally {
            done.countDown()
        }
    }
    done.await(5, TimeUnit.SECONDS)
}

fun MainActivity.testingSnapshotKeyfiles(into: File): List<File> {
    into.mkdirs()
    val out = mutableListOf<File>()
    for (uri in keyfileUrisState.value) {
        val src = uri.path?.let { File(it) } ?: continue
        if (!src.isFile) continue
        val dest = File(into, src.name)
        src.copyTo(dest, overwrite = true)
        out += dest
    }
    return out
}

fun MainActivity.testingImportFiles(files: List<File>) {
    val handle = handleState.value
    val dir = dirPathState.value
    val destDir = if (dir.isEmpty()) "/" else dir
    if (!NativeBridge.isOpen(handle)) return
    beginWork("Copying from device…")
    Thread {
        for (file in files) {
            NativeBridge.importFile(
                handle,
                destDir,
                file.absolutePath,
                ShareHelper.safeName(file.name)
            )
        }
        runOnUiThread {
            endWork()
            loadDir(handle, dir, { entriesState.value = it }, { statusState.value = it })
        }
    }.start()
}

fun MainActivity.testingSelectNames(names: Set<String>) {
    runOnUiThread { selectedNamesState.value = names }
}

fun MainActivity.testingStatus(): String = statusState.value

/** The simulated stick from [testingInjectFakeUsb] is pulled out (USB_DEVICE_DETACHED path). */
fun MainActivity.testingUnplugFakeUsb() {
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            onUsbDeviceLost(FAKE_USB_DEVICE, "was unplugged")
        } finally {
            done.countDown()
        }
    }
    done.await(5, TimeUnit.SECONDS)
}

fun MainActivity.testingTransferNamed(names: Set<String>, destLabel: String, move: Boolean): Boolean {
    val started = booleanArrayOf(false)
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            val mounts = mountedVolumesState.value
            val dest = mounts.firstOrNull { vol ->
                File(vol.path).name.equals(destLabel, ignoreCase = true) ||
                    vol.label.equals(destLabel, ignoreCase = true)
            }
            val src = dest?.let { d ->
                mounts.firstOrNull { vol ->
                    vol.handle != d.handle && vol.entries.any { it.name in names && !it.isDir }
                } ?: mounts.firstOrNull { it.handle != d.handle }
            }
            if (dest == null || src == null || src.handle == dest.handle) return@runOnUiThread
            val files = src.entries.filter { it.name in names && !it.isDir }.ifEmpty {
                entriesState.value.filter { it.name in names && !it.isDir }
            }
            if (files.isEmpty()) return@runOnUiThread
            val srcIndex = mounts.indexOfFirst { it.handle == src.handle }
            if (srcIndex >= 0) {
                persistActiveMount(dirPathState.value, entriesState.value, listTruncatedState.value)
                activeMountIndexState.intValue = srcIndex
                handleState.value = src.handle
                dirPathState.value = src.dirPath
                entriesState.value = src.entries
                listTruncatedState.value = src.truncated
            }
            selectedNamesState.value = names
            started[0] = true
            transferBetweenVolumes(
                srcHandle = src.handle,
                srcDir = src.dirPath,
                files = files,
                dest = dest,
                move = move,
                onSrcEntries = { entriesState.value = it },
                onStatus = { statusState.value = it }
            )
        } finally {
            done.countDown()
        }
    }
    done.await(5, TimeUnit.SECONDS)
    return started[0]
}

fun MainActivity.testingLastTransferReport(): String = lastTransferReportState.value

fun MainActivity.testingExportNamed(name: String, dest: File): Boolean {
    val handle = handleState.value
    if (!NativeBridge.isOpen(handle)) return false
    val dir = dirPathState.value
    val rel = if (dir.isEmpty()) name else "$dir/$name"
    dest.parentFile?.mkdirs()
    return NativeBridge.exportFile(handle, rel, dest.absolutePath) == 0
}

fun MainActivity.testingEntryNames(): List<String> = entriesState.value.map { it.name }

/** Labels the Android Files app would see. Empty unless the user allowed sharing. */
fun MainActivity.testingFilesAppRootLabels(): List<String> = OtgMountShare.roots().map { it.label }

/** Root ids the system Files app opens. Empty unless the user allowed sharing. */
fun MainActivity.testingFilesAppRootIds(): List<String> = OtgMountShare.roots().map { it.id }

/** Same path as tapping a folder row (#78: navigateTo, selection cleared). */
fun MainActivity.testingOpenDir(name: String) {
    runOnUiThread {
        val next = joinDir(dirPathState.value, name)
        if (next == null) statusState.value = EntryName.REFUSED
        else navigateTo(handleState.value, next)
    }
}

/** Same path as the Up button. */
fun MainActivity.testingGoParent() {
    runOnUiThread { navigateTo(handleState.value, parentDir(dirPathState.value)) }
}

/** Same path as a path-bar jump (#78). */
fun MainActivity.testingGoToPath(target: String) {
    runOnUiThread { navigateTo(handleState.value, target) }
}

fun MainActivity.testingDirPath(): String = dirPathState.value

fun MainActivity.testingSelectedNames(): Set<String> = selectedNamesState.value

/** Same path as the Delete button: the first selected row in the current listing. */
fun MainActivity.testingDeleteSelected() {
    runOnUiThread {
        val entry = entriesState.value.firstOrNull { it.name in selectedNamesState.value }
        if (entry == null) {
            statusState.value = "Tap a file or folder, then Delete."
            return@runOnUiThread
        }
        deleteVaultEntry(handleState.value, dirPathState.value, entry,
            { entriesState.value = it }, { statusState.value = it })
    }
}

fun MainActivity.testingCopyHeaderBackup(dest: File): Boolean {
    val src = File(cacheDir, "volume-header.bak")
    if (!src.isFile) return false
    dest.parentFile?.mkdirs()
    src.copyTo(dest, overwrite = true)
    return dest.isFile && dest.length() == src.length()
}

fun MainActivity.testingRestoreHeader(bak: File) {
    if (!bak.isFile) return
    val volumePath = pathState.value
    val text = passwordState.value
    val pim = pimState.value.toIntOrNull() ?: 0
    val keyfileUris = keyfileUrisState.value
    closeMountedVolume()
    beginWork("Restoring volume header…")
    Thread {
        val temps = mutableListOf<File>()
        try {
            val (copied, err) = copyUnlockKeyfiles(keyfileUris)
            if (err != null) {
                runOnUiThread {
                    endWork()
                    statusState.value = err
                }
                return@Thread
            }
            temps.addAll(copied)
            val rc = NativeBridge.restoreHeaders(
                volumePath,
                bak.absolutePath,
                text,
                pim,
                temps.map { it.absolutePath }.toTypedArray()
            )
            runOnUiThread {
                endWork()
                handleState.value = 0L
                entriesState.value = emptyList()
                statusState.value = if (rc == 0) {
                    "Restored volume header. Open with the password that was current when the backup was made."
                } else {
                    headerErrorMessage(rc)
                }
            }
        } catch (_: Exception) {
            runOnUiThread {
                endWork()
                statusState.value = "Restore volume header failed."
            }
        } finally {
            temps.forEach { KeyfileIo.wipe(it) }
        }
    }.start()
}

fun MainActivity.testingFireIdleTimeout() {
    runOnUiThread {
        idleHandler.removeCallbacks(idleRunnable)
        closeOpenVolumes("Idle timeout. Volume closed.")
    }
}

fun MainActivity.testingHashSelected(name: String) {
    runOnUiThread {
        val entry = entriesState.value.firstOrNull { it.name == name } ?: return@runOnUiThread
        hashVaultFiles(handleState.value, dirPathState.value, listOf(entry)) { statusState.value = it }
    }
}

fun MainActivity.testingPimEstimate(): String = PimEstimator.describe(createKdfState.value, pimState.value)

fun MainActivity.testingVolumeInfo(): String? {
    val handle = handleState.value
    if (!NativeBridge.isOpen(handle)) return null
    return NativeBridge.volumeInfo(handle)
}


/**
 * #44/#55: select [file] the way a Files pick does: the app works on a copy
 * in its cache and [file] is the source it must save back to.
 */
fun MainActivity.testingSelectContainerCopy(file: File): Boolean {
    val uri = Uri.fromFile(file)
    val cache = copyToCache(uri)
    if (cache.isEmpty()) return false
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            pathState.value = cache
            containerUriState.value = uri
            containerLabelState.value = file.name
            incomingState.value = null
            statusState.value = "Selected ${file.name}. Open volume to browse folders here."
            tabState.intValue = 0
        } finally {
            done.countDown()
        }
    }
    return done.await(5, TimeUnit.SECONDS)
}

/** Pick [uri] exactly as the Choose container button does after Files returns. */
fun MainActivity.testingPick(uri: Uri, readOnly: Boolean) {
    runOnUiThread {
        statusState.value = ""
        readOnlyOpenState.value = readOnly
        onContainerPicked(uri)
    }
}

/** #64: a file arrives (share / Open with) while a volume may be mounted. */
fun MainActivity.testingReceiveFile(file: File) {
    val done = CountDownLatch(1)
    runOnUiThread {
        try {
            handleIncoming(
                android.content.Intent(android.content.Intent.ACTION_VIEW, Uri.fromFile(file)),
                allowOwnFiles = true,
            )
        } finally {
            done.countDown()
        }
    }
    done.await(10, TimeUnit.SECONDS)
    // #15: the copy runs off the main thread now; wait for it to land.
    val deadline = System.currentTimeMillis() + 30_000
    while (incomingBusy.get() && System.currentTimeMillis() < deadline) Thread.sleep(50)
    val idle = CountDownLatch(1)
    runOnUiThread { idle.countDown() }
    idle.await(5, TimeUnit.SECONDS)
}

/** #55: the same calls the Mounted tab's Rename, Delete, and Wipe free space make. */
fun MainActivity.testingRenameNamed(name: String, newName: String) {
    runOnUiThread {
        val entry = entriesState.value.firstOrNull { it.name == name } ?: return@runOnUiThread
        renameVaultEntry(handleState.value, dirPathState.value, entry, newName,
            { entriesState.value = it }, { statusState.value = it })
    }
}

fun MainActivity.testingDeleteNamed(name: String) {
    runOnUiThread {
        val entry = entriesState.value.firstOrNull { it.name == name } ?: return@runOnUiThread
        deleteVaultEntry(handleState.value, dirPathState.value, entry,
            { entriesState.value = it }, { statusState.value = it })
    }
}

fun MainActivity.testingWipeFreeSpace() {
    runOnUiThread {
        wipeFreeSpace(handleState.value, dirPathState.value,
            { entriesState.value = it }, { statusState.value = it })
    }
}
