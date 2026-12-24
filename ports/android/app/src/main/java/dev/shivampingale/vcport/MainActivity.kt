package dev.shivampingale.vcport

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbDevice
import android.net.Uri
import android.os.Bundle
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.view.MotionEvent
import android.provider.DocumentsContract
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Check
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.Share
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Checkbox
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.IconButton
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.ScrollableTabRow
import androidx.compose.material3.Tab
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontStyle
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.core.content.IntentCompat
import java.io.File
import java.io.FileOutputStream
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.io.InputStream
import java.io.OutputStream
import kotlinx.coroutines.delay
import android.provider.OpenableColumns

data class VaultEntry(
    val name: String,
    val isDir: Boolean,
    val size: Long,
    val dosDate: Int = 0,
    val dosTime: Int = 0
)

data class MountedVolume(
    val handle: Long,
    val label: String,
    val path: String,
    val uriKey: String,
    val dirPath: String = "",
    val entries: List<VaultEntry> = emptyList(),
    val truncated: Boolean = false,
    val readOnly: Boolean = false,
    /** Free space line for the Mounted tab. Empty when it could not be counted. */
    val space: String = ""
)

internal enum class SaveBack { SAVED, MISSING, CHANGED, FAILED }

/** A closed volume whose changes are only in the app's encrypted cache copy. */
data class UnsavedContainer(
    val label: String,
    val cachePath: String,
    val uriKey: String,
    val reason: String
)

/** Session slot list. This session only; not a system drive letter. */
internal const val MOUNT_SLOTS = 8

/**
 * Android session. Open, Mounted, Create, and Tools share this activity.
 * The picked container is copied into app cache before native open. Writes
 * stay in that cache until flush, then the cache file is copied back to the
 * picked URI. Home, idle, and screen lock save and then close. Panic closes
 * and does not copy back. Native import receives a cache file.
 */
@OptIn(ExperimentalMaterial3Api::class)
class MainActivity : AppCompatActivity() {
    internal val pathState = mutableStateOf("")
    internal val containerUriState = mutableStateOf<Uri?>(null)
    internal val statusState = mutableStateOf("Stay offline. Select a VeraCrypt container, or share an encrypted file as-is.")
    internal val otgDevicesState = mutableStateOf<List<UsbDevice>>(emptyList())
    internal val usbPromptOpenState = mutableStateOf(false)
    internal val usbPromptDevicesState = mutableStateOf<List<UsbDevice>>(emptyList())
    internal val usbPreviewLabelState = mutableStateOf("")
    internal val usbListedPreviewState = mutableStateOf("")
    internal val otgCandidatesState = mutableStateOf<List<OtgCandidate>>(emptyList())
    internal var pendingOtgScsi: UsbMassStorage? = null
    internal var pendingOtgFile: File? = null
    private var usbPermissionReceiver: BroadcastReceiver? = null
    private var usbDetachReceiver: BroadcastReceiver? = null

    /**
     * What each cache copy looked like on its source when it was copied in
     * (cache path -> fingerprint). A save refuses to overwrite a source that
     * no longer matches. Memory only: nothing about the source is persisted.
     */
    private val containerFingerprints = java.util.concurrent.ConcurrentHashMap<String, SafeSave.Fingerprint>()

    /** Why the last save of a cache path failed. */
    private val lastSaveBack = java.util.concurrent.ConcurrentHashMap<String, SaveBack>()

    /**
     * Containers whose save to their source (a USB drive, SD card or cloud
     * file) failed after the volume closed. The encrypted cache copy is kept
     * so Save again or Save as copy can still deliver the changes. Panic and
     * Discard wipe it. Memory only.
     */
    internal val unsavedContainersState = mutableStateOf<List<UnsavedContainer>>(emptyList())
    private var saveAsCopyTarget: UnsavedContainer? = null
    /** Mounted handles whose USB stick went away while other work was busy. */
    private val pendingUsbLoss = mutableSetOf<Long>()
    private var pendingUsbLossReason = ""
    internal val incomingState = mutableStateOf<File?>(null)
    internal val passwordState = mutableStateOf("")
    internal val pimState = mutableStateOf("0")
    internal val createPimState = mutableStateOf("0")
    internal val createHiddenPimState = mutableStateOf("0")
    internal val newPimState = mutableStateOf("0")
    internal val hiddenProtectPimState = mutableStateOf("0")
    internal val keyfileUrisState = mutableStateOf(listOf<Uri>())
    internal val headerKeyfileUrisState = mutableStateOf(listOf<Uri>())
    internal val basketUrisState = mutableStateOf(listOf<Uri>())
    internal val basketHashesState = mutableStateOf(mapOf<String, String>())
    internal val hiddenKeyfileUrisState = mutableStateOf(listOf<Uri>())
    internal val keyfileGenNameState = mutableStateOf("keyfile.bin")
    internal val keyfileGenCountState = mutableStateOf("1")
    internal val containerLabelState = mutableStateOf("")
    internal val handleState = mutableStateOf(0L)
    internal val mountedVolumesState = mutableStateOf(listOf<MountedVolume>())
    internal val activeMountIndexState = mutableIntStateOf(0)
    internal val entriesState = mutableStateOf(listOf<VaultEntry>())
    internal val selectedNamesState = mutableStateOf(setOf<String>())
    internal val dirPathState = mutableStateOf("")
    internal val listTruncatedState = mutableStateOf(false)
    internal val busyState = mutableStateOf(false)
    private val transferQueue = TransferQueue()
    internal val transferJobsState = mutableStateOf<List<TransferJob>>(emptyList())
    internal val transferEtaState = mutableStateOf("")
    internal val lastTransferReportState = mutableStateOf("")
    internal val hashResultState = mutableStateOf("")
    internal val pimEstimateResultState = mutableStateOf("")
    internal val useBackupHeaderState = mutableStateOf(false)
    internal val readOnlyOpenState = mutableStateOf(false)
    internal val idleMinutesState = mutableIntStateOf(0)
    internal val trueCryptModeState = mutableStateOf(false)
    internal val protectHiddenState = mutableStateOf(false)
    internal val tabState = mutableIntStateOf(0)
    internal val sessionResetPulseState = mutableIntStateOf(0)
    internal val lastPlainFilesState = mutableStateOf(listOf<File>())
    internal val previewFileState = mutableStateOf<File?>(null)
    internal val previewNameState = mutableStateOf("")
    internal val pendingCreatedPathState = mutableStateOf("")
    internal val createPasswordState = mutableStateOf("")
    internal val createHiddenPasswordState = mutableStateOf("")
    internal val createCipherState = mutableStateOf(NativeBridge.DEFAULT_CIPHER)
    internal val createKdfState = mutableStateOf(NativeBridge.DEFAULT_KDF)
    internal val createFilesystemState = mutableStateOf("FAT")
    internal val createFullFormatState = mutableStateOf(false)
    internal val createFileNameState = mutableStateOf("volume.hc")
    internal val createSizeAmountState = mutableStateOf("16")
    internal val createSizeUnitState = mutableStateOf(SizeUnit.MiB)
    internal val createHiddenState = mutableStateOf(false)
    internal val createHiddenSizeAmountState = mutableStateOf("4")
    internal val createHiddenSizeUnitState = mutableStateOf(SizeUnit.MiB)
    internal val entropyPercentState = mutableIntStateOf(0)
    internal val newPasswordState = mutableStateOf("")
    internal val hiddenProtectPasswordState = mutableStateOf("")
    private var suppressLock = false
    internal val idleHandler = Handler(Looper.getMainLooper())
    internal val idleRunnable = Runnable {
        if (!suppressLock && NativeBridge.isOpen(handleState.value)) {
            closeOpenVolumes("Idle timeout. Volume closed.")
        }
    }
    private var screenOffReceiver: BroadcastReceiver? = null
    private var lastUnlockPassword = ""
    private var lastUnlockPim = "0"
    /** #64: the container (URI or path) the remembered secret unlocked. */
    private var lastUnlockKey = ""
    private var pendingContainerPfd: ParcelFileDescriptor? = null
    /** Native path of the selected container when it is read where it is. Empty otherwise. */
    @Volatile
    private var inPlacePick = ""
    private var driveEjectReceiver: BroadcastReceiver? = null
    private val liveContainerPfds = mutableMapOf<Long, ParcelFileDescriptor>()
    /** Last SAF/cache copy failure (space vs unreadable). Read on the UI thread after bind. */
    private var lastContainerCopyError = ""
    /** File pickers stop this activity. Do not wipe session fields in that gap. */
    internal fun holdLockForPicker() {
        suppressLock = true
    }

    /** Key of the container the header tools act on: its source URI, else its path. */
    internal fun selectedContainerKey(): String =
        containerUriState.value?.toString() ?: pathState.value

    /** #64: the remembered secret is used only for the container it unlocked. */
    private fun rememberedSecretApplies(): Boolean =
        HeaderCommit.secretApplies(lastUnlockKey, selectedContainerKey())

    private fun unlockPassword(form: String, useText: Boolean): String {
        if (!useText) return ""
        return form.ifEmpty { if (rememberedSecretApplies()) lastUnlockPassword else "" }
    }

    private fun unlockPimText(formPassword: String, formPim: String): String {
        return if (formPassword.isEmpty() && lastUnlockPassword.isNotEmpty() && rememberedSecretApplies())
            lastUnlockPim
        else
            formPim
    }

    /** Keyfiles the mounted volume was opened with, only while that container is selected. */
    private fun rememberedHeaderKeyfiles(): List<Uri> =
        if (rememberedSecretApplies()) headerKeyfileUrisState.value else emptyList()

    private fun rememberUnlock(password: String, pimText: String, key: String) {
        lastUnlockPassword = password
        lastUnlockPim = pimText.ifBlank { "0" }
        lastUnlockKey = key
    }

    private fun forgetUnlock() {
        lastUnlockPassword = ""
        lastUnlockPim = "0"
        lastUnlockKey = ""
    }

    /** Clear Volume-tab unlock fields after a successful mount. Tools still uses [lastUnlockPassword]. */
    private fun wipeUnlockForm() {
        passwordState.value = ""
        pimState.value = "0"
        hiddenProtectPasswordState.value = ""
        hiddenProtectPimState.value = "0"
        useBackupHeaderState.value = false
        readOnlyOpenState.value = false
        trueCryptModeState.value = false
        protectHiddenState.value = false
    }

    /**
     * Instrumented tests skip SAF CreateDocument / OpenDocument sheets so a
     * session can finish Create → save → Open on the emulator. Production
     * still uses the system pickers. Release builds can never turn it on
     * (#16): the setter ignores true unless this is a debug build. The test
     * hooks that set it live in androidTest (MainActivityTestHooks.kt).
     */
    internal var skipSystemPickersForTests = false
        set(value) {
            field = value && BuildConfig.DEBUG
        }

    private fun lookPrefs() = getSharedPreferences("vc_port_look", MODE_PRIVATE)

    private fun sessionPrefs() = getSharedPreferences("vc_port_session", MODE_PRIVATE)

    private fun loadIdleMinutes(): Int {
        val n = sessionPrefs().getInt("idle_minutes", 0)
        return n.coerceIn(0, SessionIdle.MAX_MINUTES)
    }

    private fun saveIdleMinutes(minutes: Int) {
        sessionPrefs().edit().putInt("idle_minutes", minutes).apply()
        idleMinutesState.intValue = minutes
        armIdleTimer()
    }

    private fun armIdleTimer() {
        idleHandler.removeCallbacks(idleRunnable)
        val minutes = idleMinutesState.intValue
        if (minutes <= 0 || !NativeBridge.isOpen(handleState.value)) return
        idleHandler.postDelayed(idleRunnable, minutes * 60_000L)
    }

    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        if (ev.action == MotionEvent.ACTION_DOWN || ev.action == MotionEvent.ACTION_MOVE) {
            armIdleTimer()
        }
        return super.dispatchTouchEvent(ev)
    }

    private fun loadSkin(): VcSkin {
        val name = lookPrefs().getString("skin", VcSkin.Desktop.name) ?: VcSkin.Desktop.name
        return when (name) {
            VcSkin.Signal.name, "DarkMode" -> VcSkin.Signal
            else -> VcSkin.Desktop
        }
    }

    internal fun saveSkin(skin: VcSkin) {
        lookPrefs().edit().putString("skin", skin.name).apply()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        Hardening.protectWindow(this)
        idleMinutesState.intValue = loadIdleMinutes()
        PanicBus.register(panicTarget)
        handleIncoming(intent)
        screenOffReceiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context?, intent: Intent?) {
                if (intent?.action == Intent.ACTION_SCREEN_OFF &&
                    (NativeBridge.isOpen(handleState.value) || mountedVolumesState.value.isNotEmpty())
                ) {
                    closeOpenVolumes("Screen locked. Volume closed.")
                }
            }
        }
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(screenOffReceiver, IntentFilter(Intent.ACTION_SCREEN_OFF), Context.RECEIVER_NOT_EXPORTED)
        } else {
            @Suppress("UnspecifiedRegisterReceiverFlag")
            registerReceiver(screenOffReceiver, IntentFilter(Intent.ACTION_SCREEN_OFF))
        }
        driveEjectReceiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context?, intent: Intent?) {
                onDriveEjected(intent?.data?.path)
            }
        }
        val ejectFilter = IntentFilter().apply {
            addAction(Intent.ACTION_MEDIA_EJECT)
            addAction(Intent.ACTION_MEDIA_UNMOUNTED)
            addAction(Intent.ACTION_MEDIA_REMOVED)
            addAction(Intent.ACTION_MEDIA_BAD_REMOVAL)
            addDataScheme("file")
        }
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(driveEjectReceiver, ejectFilter, Context.RECEIVER_NOT_EXPORTED)
        } else {
            @Suppress("UnspecifiedRegisterReceiverFlag")
            registerReceiver(driveEjectReceiver, ejectFilter)
        }
        usbPermissionReceiver = OtgUsb.registerPermissionReceiver(this) { device, granted ->
            usbPromptOpenState.value = false
            if (!granted) {
                otgDevicesState.value = otgDevicesState.value.filter { !OtgUsb.sameDevice(it, device) }
                statusState.value = "USB permission denied. That disk is not listed under USB devices."
                return@registerPermissionReceiver
            }
            val live = OtgUsb.massStorageDevices(this).firstOrNull { OtgUsb.sameDevice(it, device) }
            if (live == null) {
                statusState.value = "That USB disk was unplugged before permission arrived. Plug it in and Scan USB disks."
                return@registerPermissionReceiver
            }
            addPermittedUsbDevice(live)
            openUsbMassStorage(live)
        }
        usbDetachReceiver = OtgUsb.registerDetachReceiver(this) { device ->
            onUsbDeviceLost(device.deviceName, "was unplugged")
        }
        setContent {
            var skin by remember { mutableStateOf(loadSkin()) }
            VcPortTheme(skin = skin) {
                var path by pathState
                var containerUri by containerUriState
                var password by passwordState
                var pim by pimState
                var keyfileUris by keyfileUrisState
                var basketUris by basketUrisState
                var basketHashes by basketHashesState
                var hiddenKeyfileUris by hiddenKeyfileUrisState
                var keyfileGenName by keyfileGenNameState
                var keyfileGenCount by keyfileGenCountState
                var containerLabel by containerLabelState
                var useTextPassword by remember { mutableStateOf(true) }
                var shareWithFiles by remember { mutableStateOf(OtgMountShare.shareWithFiles) }
                var otgDevices by otgDevicesState
                var usbPromptOpen by usbPromptOpenState
                var usbPromptDevices by usbPromptDevicesState
                var usbPreviewLabel by usbPreviewLabelState
                var usbListedPreview by usbListedPreviewState
                var otgCandidates by otgCandidatesState
                var status by statusState
                var entries by entriesState
                var handle by handleState
                var mountedVolumes by mountedVolumesState
                var activeMountIndex by activeMountIndexState
                var dirPath by dirPathState
                var listTruncated by listTruncatedState
                var busy by busyState
                var transferJobs by transferJobsState
                var transferEta by transferEtaState
                var hashResult by hashResultState
                var pimEstimateResult by pimEstimateResultState
                var tab by tabState
                var sessionResetPulse by sessionResetPulseState
                var previewFile by previewFileState
                var previewName by previewNameState
                val tabScroll = rememberScrollState()
                LaunchedEffect(tab) { tabScroll.scrollTo(0) }
                var createCipher by createCipherState
                var createKdf by createKdfState
                var createSizeAmount by createSizeAmountState
                var createSizeUnit by createSizeUnitState
                var createFilesystem by createFilesystemState
                var createHiddenSizeAmount by createHiddenSizeAmountState
                var createHiddenSizeUnit by createHiddenSizeUnitState
                var createPassword by createPasswordState
                var createPim by createPimState
                var createHidden by createHiddenState
                var createHiddenPassword by createHiddenPasswordState
                var createHiddenPim by createHiddenPimState
                var createFileName by createFileNameState
                LaunchedEffect(basketUris, createHidden, createHiddenSizeAmount, createHiddenSizeUnit) {
                    if (basketUris.isEmpty()) return@LaunchedEffect
                    val hidden = if (createHidden) {
                        SizeUnits.toBytes(createHiddenSizeAmount.toLongOrNull() ?: 0L, createHiddenSizeUnit)
                    } else {
                        0L
                    }
                    val asked = SizeUnits.toBytes(
                        createSizeAmount.toLongOrNull() ?: 0L,
                        createSizeUnit
                    ).coerceAtLeast(SizeUnits.MIN_VOLUME)
                    val bytes = volumeBytesForBasket(asked, basketUris, hidden)
                    val (n, unit) = SizeUnits.fit(bytes)
                    createSizeAmount = n.toString()
                    createSizeUnit = unit
                }
                var entropyPercent by entropyPercentState
                var newPassword by newPasswordState
                var newPim by newPimState
                var headerKdf by remember { mutableStateOf("(keep current)") }
                var useBackupHeader by useBackupHeaderState
                var readOnlyOpen by readOnlyOpenState
                val idleSplit = SessionIdle.split(idleMinutesState.intValue)
                var idleAmount by remember { mutableStateOf(idleSplit.first.toString()) }
                var idleUnit by remember { mutableStateOf(idleSplit.second) }
                var trueCryptMode by trueCryptModeState
                var protectHidden by protectHiddenState
                var hiddenProtectPassword by hiddenProtectPasswordState
                var hiddenProtectPim by hiddenProtectPimState
                var namePrompt by remember { mutableStateOf<String?>(null) }
                var namePromptValue by remember { mutableStateOf("") }
                var pendingExportFile by remember { mutableStateOf<File?>(null) }
                var pendingSaveName by remember { mutableStateOf("") }
                var pendingSaveMove by remember { mutableStateOf(false) }
                var pendingExportNames by remember { mutableStateOf(listOf<String>()) }
                var pendingFromDeviceMove by remember { mutableStateOf(false) }
                var showOpenAnother by remember { mutableStateOf(false) }
                var transferMove by remember { mutableStateOf<Boolean?>(null) }
                var selectedNames by selectedNamesState
                var lastPlainFiles by lastPlainFilesState
                var incoming by incomingState
                val colors = MaterialTheme.colorScheme
                LaunchedEffect(dirPath, handle, activeMountIndex) {
                    selectedNames = emptySet()
                    hashResult = ""
                }
                var overlayTitle by remember { mutableStateOf("") }
                var overlayPercent by remember { mutableIntStateOf(-1) }
                LaunchedEffect(busy) {
                    if (!busy) {
                        overlayPercent = -1
                        overlayTitle = ""
                        return@LaunchedEffect
                    }
                    overlayTitle = status
                    overlayPercent = NativeBridge.progressPercent()
                    while (true) {
                        val phase = NativeBridge.progressPhase()
                        val nextTitle = phase.ifEmpty { status }
                        val nextPct = NativeBridge.progressPercent()
                        if (overlayTitle != nextTitle) overlayTitle = nextTitle
                        if (overlayPercent != nextPct) overlayPercent = nextPct
                        delay(100)
                    }
                }
                val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
                    if (uri != null) onContainerPicked(uri)
                }
                val shareEncPicker = rememberLauncherForActivityResult(
                    ActivityResultContracts.OpenMultipleDocuments()
                ) { uris: List<Uri> ->
                    if (uris.isNotEmpty()) {
                        uris.forEach { ShareHelper.persistRead(this@MainActivity, it) }
                        status = "Sharing ${uris.size} encrypted file(s) as-is."
                        suppressLock = true
                        ShareHelper.shareUris(this@MainActivity, uris, "Share encrypted file")
                    }
                }
                val keyfilePicker = rememberLauncherForActivityResult(
                    ActivityResultContracts.OpenMultipleDocuments()
                ) { uris: List<Uri> ->
                    val kept = keyfileUris.toMutableList()
                    var failed: String? = null
                    val skipped = mutableListOf<String>()
                    for (uri in uris) {
                        ShareHelper.persistRead(this@MainActivity, uri)
                        val copied = KeyfileIo.copyOwned(this@MainActivity, uri)
                        if (copied == null) {
                            failed = ShareHelper.displayName(this@MainActivity, uri) ?: "keyfile"
                        } else {
                            val owned = Uri.fromFile(copied)
                            if (sessionHasKeyfile(kept, copied)) {
                                skipped += copied.name
                            } else {
                                kept += owned
                            }
                        }
                    }
                    keyfileUris = kept
                    status = keyfileAddStatus(failed, skipped, nested = false)
                }
                val hiddenKeyfilePicker = rememberLauncherForActivityResult(
                    ActivityResultContracts.OpenMultipleDocuments()
                ) { uris: List<Uri> ->
                    val kept = hiddenKeyfileUris.toMutableList()
                    var failed: String? = null
                    val skipped = mutableListOf<String>()
                    for (uri in uris) {
                        ShareHelper.persistRead(this@MainActivity, uri)
                        val copied = KeyfileIo.copyOwned(this@MainActivity, uri)
                        if (copied == null) {
                            failed = ShareHelper.displayName(this@MainActivity, uri) ?: "keyfile"
                        } else {
                            val owned = Uri.fromFile(copied)
                            if (sessionHasKeyfile(kept, copied)) {
                                skipped += copied.name
                            } else {
                                kept += owned
                            }
                        }
                    }
                    hiddenKeyfileUris = kept
                    status = keyfileAddStatus(failed, skipped, nested = true)
                }
                val basketPicker = rememberLauncherForActivityResult(
                    ActivityResultContracts.OpenMultipleDocuments()
                ) { uris: List<Uri> ->
                    if (uris.isEmpty()) return@rememberLauncherForActivityResult
                    val kept = basketUris.toMutableList()
                    for (uri in uris) {
                        ShareHelper.persistRead(this@MainActivity, uri)
                        if (uri !in kept) kept += uri
                    }
                    basketUris = kept
                    val hidden = if (createHidden) {
                        SizeUnits.toBytes(
                            createHiddenSizeAmount.toLongOrNull() ?: 0L,
                            createHiddenSizeUnit
                        )
                    } else {
                        0L
                    }
                    status = "Basket: ${basketSummary(kept, hidden)}. SHA-256 runs in this session only."
                    Thread {
                        val extra = kept.associate { uri ->
                            uri.toString() to (BasketHash.sha256(this@MainActivity, uri) ?: "")
                        }.filterValues { it.isNotEmpty() }
                        runOnUiThread {
                            basketHashes = basketHashes + extra
                        }
                    }.start()
                }
                val unsavedContainers by unsavedContainersState
                val unsavedCopySaver = rememberLauncherForActivityResult(
                    ActivityResultContracts.CreateDocument("application/octet-stream")
                ) { uri: Uri? ->
                    val entry = saveAsCopyTarget
                    saveAsCopyTarget = null
                    if (uri != null && entry != null) saveUnsavedAsCopy(entry, uri)
                }
                val createSaver = rememberLauncherForActivityResult(
                    ActivityResultContracts.CreateDocument("application/octet-stream")
                ) { uri: Uri? ->
                    val srcPath = pendingCreatedPathState.value
                    if (uri != null && srcPath.isNotEmpty() && File(srcPath).exists()) {
                        val savedName = ShareHelper.displayName(this@MainActivity, uri)
                            ?: File(srcPath).name
                        ShareHelper.persistRead(this@MainActivity, uri)
                        if (copyFileToUri(File(srcPath), uri)) {
                            incoming = null
                            val dropped = dropSlotsSavingTo(uri)
                            val note = if (dropped.isEmpty()) "" else
                                " Closed ${dropped.joinToString()} without saving, because the new volume replaced that file."
                            wipeCreateSecrets(
                                "Saved $savedName.$note Session cleared. Choose a volume, then Open."
                            )
                        } else {
                            status = "Created in app cache, but could not save a copy."
                        }
                    } else if (srcPath.isNotEmpty()) {
                        discardPendingCreate()
                    }
                }
                val toolSaver = rememberLauncherForActivityResult(
                    ActivityResultContracts.CreateDocument("application/octet-stream")
                ) { uri: Uri? ->
                    val file = pendingExportFile
                    if (uri != null && file != null && file.exists()) {
                        ShareHelper.persistRead(this@MainActivity, uri)
                        status = saveToolFile(file, uri)
                    }
                }
                val restoreHeaderPicker = rememberLauncherForActivityResult(
                    ActivityResultContracts.OpenDocument()
                ) { uri: Uri? ->
                    if (uri != null) {
                        restoreVolumeHeader(
                            volumePath = path,
                            backupUri = uri,
                            password = password,
                            pimText = pim,
                            useTextPassword = useTextPassword,
                            keyfileUris = keyfileUris,
                            onHandle = { handle = it },
                            onEntries = { entries = it },
                            onStatus = { status = it }
                        )
                    }
                }
                val copyFromDevicePicker = rememberLauncherForActivityResult(
                    ActivityResultContracts.OpenMultipleDocuments()
                ) { uris: List<Uri> ->
                    if (uris.isNotEmpty()) {
                        importFromDevice(
                            handle = handle,
                            dirPath = dirPath,
                            uris = uris,
                            existingNames = entries.filter { !it.isDir }.map { it.name }.toSet(),
                            move = pendingFromDeviceMove,
                            onEntries = { entries = it },
                            onStatus = { status = it }
                        )
                    }
                }
                val saveToDevicePicker = rememberLauncherForActivityResult(
                    ActivityResultContracts.CreateDocument("application/octet-stream")
                ) { uri: Uri? ->
                    val name = pendingSaveName
                    if (uri != null && name.isNotEmpty()) {
                        val entry = entries.firstOrNull { it.name == name && !it.isDir }
                        if (entry != null) {
                            exportToDevice(
                                handle = handle,
                                dirPath = dirPath,
                                entry = entry,
                                uri = uri,
                                move = pendingSaveMove,
                                onEntries = { entries = it },
                                onStatus = { status = it }
                            )
                        }
                    }
                }
                val saveToFolderPicker = rememberLauncherForActivityResult(
                    ActivityResultContracts.OpenDocumentTree()
                ) { tree: Uri? ->
                    val names = pendingExportNames
                    if (tree != null && names.isNotEmpty()) {
                        exportManyToDevice(
                            handle = handle,
                            dirPath = dirPath,
                            files = entries.filter { it.name in names && !it.isDir },
                            treeUri = tree,
                            move = pendingSaveMove,
                            onEntries = { entries = it },
                            onStatus = { status = it }
                        )
                    }
                }

                fun runPanic() {
                    panicWipe()
                    password = ""
                    createPassword = ""
                    createHiddenPassword = ""
                    hiddenProtectPassword = ""
                    newPassword = ""
                    handle = 0
                    entries = emptyList()
                    dirPath = ""
                    basketUris = emptyList()
                    status = PANIC_DONE
                }

                Box(Modifier.fillMaxSize()) {
                Scaffold(
                    modifier = Modifier.imePadding(),
                    containerColor = Color.Transparent,
                    topBar = {
                        Box(Modifier.background(skinHeaderBrush(skin))) {
                        TopAppBar(
                            title = {
                                Row(verticalAlignment = Alignment.CenterVertically) {
                                    Icon(Icons.Filled.Lock, contentDescription = null, tint = colors.onPrimary)
                                    Spacer(Modifier.padding(6.dp))
                                    Column {
                                        Text(
                                            "VC Port ${BuildConfig.PORT_VERSION}",
                                            style = MaterialTheme.typography.titleLarge
                                        )
                                        Text(
                                            when {
                                                mountedVolumes.size > 1 ->
                                                    "${mountedVolumes.size} volumes mounted"
                                                NativeBridge.isOpen(handle) ->
                                                    "Mounted in this app"
                                                else ->
                                                    "Stay offline. This build has no network."
                                            },
                                            style = MaterialTheme.typography.labelSmall,
                                            color = colors.onPrimary.copy(alpha = 0.85f),
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis
                                        )
                                    }
                                }
                            },
                            actions = {
                                if (NativeBridge.isOpen(handle)) {
                                    TextButton(
                                        onClick = { lockSession() },
                                        enabled = !busy,
                                        colors = ButtonDefaults.textButtonColors(contentColor = colors.onPrimary)
                                    ) { Text("Dismount") }
                                }
                                TextButton(
                                    onClick = { runPanic() },
                                    modifier = Modifier.testTag("panic_wipe"),
                                    colors = ButtonDefaults.textButtonColors(contentColor = colors.onPrimary)
                                ) {
                                    Icon(
                                        Icons.Filled.Warning,
                                        contentDescription = null,
                                        tint = colors.error
                                    )
                                    Spacer(Modifier.width(4.dp))
                                    Text("Panic wipe", maxLines = 1)
                                }
                            },
                            colors = TopAppBarDefaults.topAppBarColors(
                                containerColor = Color.Transparent,
                                titleContentColor = colors.onPrimary,
                                actionIconContentColor = colors.onPrimary
                            )
                        )
                        }
                    },
                    bottomBar = {
                        val incomingFile = incoming
                        val selectedFiles = entries.filter { it.name in selectedNames && !it.isDir }
                        val cipherName = when {
                            containerLabel.isNotEmpty() -> containerLabel
                            incomingFile != null -> incomingFile.name
                            else -> containerUri?.let { ShareHelper.displayName(this@MainActivity, it) }
                                ?: path.takeIf { it.isNotEmpty() && !nativePathIsInternal(it) }?.let { File(it).name }
                        }
                        val inFrontLabel = when {
                            selectedFiles.isNotEmpty() ->
                                selectedFiles.joinToString { it.name } + " — decrypted from the open volume"
                            lastPlainFiles.any { it.exists() } ->
                                lastPlainFiles.joinToString { it.name } + " — decrypted copy"
                            cipherName != null ->
                                "$cipherName — encrypted file in front"
                            else ->
                                "Nothing in front. Select a container or file, then share from here."
                        }
                        val canDecrypted = selectedFiles.isNotEmpty() ||
                            lastPlainFiles.any { it.exists() }
                        InFrontShareBar(
                            label = inFrontLabel,
                            canShareEncrypted = true,
                            canShareDecrypted = canDecrypted,
                            busy = busy,
                            onShareEncrypted = {
                                shareInFrontEncrypted(
                                    incoming = incomingFile,
                                    containerUri = containerUri,
                                    path = path,
                                    pickEncrypted = {
                                        holdLockForPicker()
                                        shareEncPicker.launch(arrayOf("*/*"))
                                    },
                                    onStatus = { status = it }
                                )
                            },
                            onShareDecrypted = {
                                shareInFrontDecrypted(
                                    handle = handle,
                                    dirPath = dirPath,
                                    selected = selectedFiles,
                                    lastPlain = lastPlainFiles
                                ) { status = it }
                            }
                        )
                    }
                ) { inner ->
                    Column(
                        Modifier
                            .padding(inner)
                            .fillMaxSize()
                    ) {
                        StatusBanner(
                            status = status,
                            resetPulse = sessionResetPulse,
                            modifier = Modifier.padding(horizontal = 16.dp, vertical = 4.dp)
                        )
                        unsavedContainers.forEach { entry ->
                            VcCard(Modifier.padding(horizontal = 16.dp, vertical = 4.dp).testTag("unsaved_container")) {
                                Text("${entry.label} is not saved", style = MaterialTheme.typography.titleMedium)
                                Text(
                                    "${entry.reason} Your changes are kept in this app's encrypted copy until you save or discard them.",
                                    style = MaterialTheme.typography.bodySmall
                                )
                                FilledTonalButton(
                                    onClick = { retryUnsaved(entry) },
                                    enabled = !busy,
                                    modifier = Modifier.fillMaxWidth().testTag("unsaved_retry")
                                ) { Text("Save again") }
                                OutlinedButton(
                                    onClick = {
                                        saveAsCopyTarget = entry
                                        suppressLock = true
                                        unsavedCopySaver.launch(entry.label)
                                    },
                                    enabled = !busy,
                                    modifier = Modifier.fillMaxWidth().testTag("unsaved_copy")
                                ) { Text("Save as copy") }
                                TextButton(
                                    onClick = {
                                        forgetUnsaved(entry)
                                        status = "Discarded the unsaved copy of ${entry.label}. The original was not touched."
                                    },
                                    enabled = !busy,
                                    modifier = Modifier.fillMaxWidth().testTag("unsaved_discard")
                                ) { Text("Discard changes") }
                            }
                        }
                        incoming?.let { file ->
                            VcCard(Modifier.padding(horizontal = 16.dp, vertical = 4.dp)) {
                                Text("Received ${file.name} from another app.", style = MaterialTheme.typography.titleMedium)
                                FilledTonalButton(
                                    onClick = {
                                        path = copyIncomingAsContainer(file)
                                        containerLabel = file.name
                                        containerUri = null
                                        tab = 0
                                        status = if (path.isEmpty())
                                            lastContainerCopyError.ifEmpty { SizeUnits.APP_STORAGE_UNREADABLE }
                                        else
                                            "Selected ${file.name}. Open volume to browse folders here."
                                    },
                                    enabled = !busy,
                                    modifier = Modifier.fillMaxWidth()
                                ) { Text("Open as container") }
                                OutlinedButton(
                                    onClick = {
                                        beginShare()
                                        ShareHelper.shareFiles(this@MainActivity, listOf(file), "Share encrypted file")
                                    },
                                    modifier = Modifier.fillMaxWidth()
                                ) { Text("Share encrypted") }
                            }
                        }
                            ScrollableTabRow(
                                selectedTabIndex = tab.coerceIn(0, 3),
                                containerColor = if (skin == VcSkin.Desktop) {
                                    colors.surface.copy(alpha = 0.94f)
                                } else {
                                    colors.background.copy(alpha = 0.35f)
                                },
                                contentColor = colors.primary,
                                edgePadding = 8.dp,
                                indicator = { positions ->
                                    val i = tab.coerceIn(0, positions.lastIndex.coerceAtLeast(0))
                                    if (positions.isNotEmpty()) {
                                        SkinTabIndicator(positions[i])
                                    }
                                }
                            ) {
                                Tab(selected = tab == 0, onClick = { tab = 0 }, modifier = Modifier.testTag("tab_volume"), text = { Text("Volume") })
                                Tab(selected = tab == 1, onClick = { tab = 1 }, modifier = Modifier.testTag("tab_create"), text = { Text("Create") })
                                Tab(selected = tab == 2, onClick = { tab = 2 }, modifier = Modifier.testTag("tab_mounted"), text = { Text("Mounted") })
                                Tab(selected = tab == 3, onClick = { tab = 3 }, modifier = Modifier.testTag("tab_tools"), text = { Text("Tools") })
                            }
                            @Composable
                            fun BindOpenVolumeForm(mountedSlot: Boolean, onCancel: (() -> Unit)?) {
                                OpenVolumeForm(
                                    busy = busy,
                                    mountedSlot = mountedSlot,
                                    containerLabel = containerLabel,
                                    shownPath = path.takeIf { it.isNotEmpty() && !nativePathIsInternal(it) },
                                    onChooseContainer = {
                                        holdLockForPicker()
                                        picker.launch(arrayOf("*/*"))
                                    },
                                    onShareEncryptedPick = {
                                        holdLockForPicker()
                                        shareEncPicker.launch(arrayOf("*/*"))
                                    },
                                    onShareThis = if (containerUri != null || path.isNotEmpty()) {
                                        {
                                            shareEncryptedVolume(containerUri, path) { status = it }
                                        }
                                    } else {
                                        null
                                    },
                                    otgSlot = {
                                        if (BuildConfig.ENABLE_OTG_DISK) {
                                            OtgVolumePanel(
                                                busy = busy,
                                                devices = otgDevices,
                                                promptOpen = usbPromptOpen,
                                                promptDevices = usbPromptDevices,
                                                previewLabel = usbPreviewLabel,
                                                listedPreview = usbListedPreview,
                                                deviceHasPermission = { OtgUsb.hasPermission(this@MainActivity, it) },
                                                candidates = otgCandidates,
                                                shareWithFiles = shareWithFiles,
                                                onShareWithFiles = {
                                                    shareWithFiles = it
                                                    OtgMountShare.shareWithFiles = it
                                                    refreshDocumentRoots()
                                                },
                                                onScan = {
                                                    pendingOtgFile = null
                                                    val found = OtgUsb.massStorageDevices(this@MainActivity)
                                                    usbPromptDevices = found
                                                    otgCandidates = emptyList()
                                                    otgDevices = otgDevices.mapNotNull { selected ->
                                                        found.firstOrNull {
                                                            OtgUsb.sameDevice(it, selected) &&
                                                                OtgUsb.hasPermission(this@MainActivity, it)
                                                        }
                                                    }
                                                    if (found.isEmpty()) {
                                                        usbPromptOpen = false
                                                        usbPreviewLabel = ""
                                                        usbListedPreview = ""
                                                        status = "No USB mass-storage device. Plug a stick, then Scan USB disks. This never auto-mounts."
                                                    } else {
                                                        usbPromptOpen = true
                                                        status = "Select a USB device. Grant permission and it shows up under USB devices. Nothing auto-mounts."
                                                    }
                                                },
                                                onDismissPrompt = {
                                                    usbPromptOpen = false
                                                    usbPreviewLabel = ""
                                                },
                                                onChoosePreview = {
                                                    usbPromptOpen = false
                                                    status = "Grant USB permission. The disk shows up under USB devices after you allow it. Still no auto-mount."
                                                },
                                                onChoosePromptDevice = { device ->
                                                    usbPromptOpen = false
                                                    if (OtgUsb.hasPermission(this@MainActivity, device)) {
                                                        addPermittedUsbDevice(device)
                                                        openUsbMassStorage(device)
                                                    } else {
                                                        OtgUsb.requestPermission(this@MainActivity, device)
                                                        status = "Grant USB permission. The disk shows up under USB devices after you allow it. Still no auto-mount."
                                                    }
                                                },
                                                onPickDevice = { device ->
                                                    if (OtgUsb.hasPermission(this@MainActivity, device)) {
                                                        openUsbMassStorage(device)
                                                    } else {
                                                        otgDevices = otgDevices.filter { !OtgUsb.sameDevice(it, device) }
                                                        OtgUsb.requestPermission(this@MainActivity, device)
                                                        status = "Grant USB permission. The disk shows up under USB devices after you allow it. Still no auto-mount."
                                                    }
                                                },
                                                onPickPartition = { cand ->
                                                    releaseUnopenedUsbSlot(path)
                                                    val scsi = pendingOtgScsi
                                                    val fake = pendingOtgFile
                                                    when {
                                                        scsi != null -> {
                                                            try {
                                                                pendingOtgScsi = null
                                                                val otgPath = OtgBlockStore.bind(scsi, cand)
                                                                path = otgPath
                                                                containerUri = null
                                                                containerLabel = cand.label
                                                                status = "Selected ${cand.label}. Type the volume password and Open volume. Files app stays closed until you tick Allow Files to browse."
                                                            } catch (_: Exception) {
                                                                status = "Could not bind USB partition."
                                                                scsi.close()
                                                            }
                                                        }
                                                        // Only the androidTest fake-USB hook sets this (#16).
                                                        fake != null && BuildConfig.DEBUG -> {
                                                            try {
                                                                pendingOtgFile = null
                                                                val otgPath = OtgBlockStore.bindFile(
                                                                    fake,
                                                                    cand.byteOffset,
                                                                    cand.byteLength,
                                                                    cand.label,
                                                                    deviceName = FAKE_USB_DEVICE
                                                                )
                                                                path = otgPath
                                                                containerUri = null
                                                                containerLabel = cand.label
                                                                status = "Selected ${cand.label}. Type the volume password and Open volume. Files app stays closed until you tick Allow Files to browse."
                                                            } catch (_: Exception) {
                                                                status = "Could not bind USB partition."
                                                            }
                                                        }
                                                        else -> status = "Scan USB disks again."
                                                    }
                                                }
                                            )
                                        }
                                    },
                                    useTextPassword = useTextPassword,
                                    onUseTextPassword = { useTextPassword = it },
                                    password = password,
                                    onPassword = { password = it },
                                    pim = pim,
                                    onPim = { pim = it },
                                    keyfileLabels = keyfileUris.map {
                                        ShareHelper.displayName(this@MainActivity, it) ?: it.toString()
                                    },
                                    onRemoveKeyfile = { index ->
                                        keyfileUris = keyfileUris.filterIndexed { i, _ -> i != index }
                                    },
                                    onAddKeyfiles = {
                                        holdLockForPicker()
                                        keyfilePicker.launch(arrayOf("*/*"))
                                    },
                                    useBackupHeader = useBackupHeader,
                                    onBackupHeader = { useBackupHeader = it },
                                    readOnly = readOnlyOpen,
                                    onReadOnly = { readOnlyOpen = it },
                                    trueCryptMode = trueCryptMode,
                                    onTrueCryptMode = { trueCryptMode = it },
                                    protectHidden = protectHidden,
                                    onProtectHidden = { protectHidden = it },
                                    hiddenPassword = hiddenProtectPassword,
                                    onHiddenPassword = { hiddenProtectPassword = it },
                                    hiddenPim = hiddenProtectPim,
                                    onHiddenPim = { hiddenProtectPim = it },
                                    idleAmount = idleAmount,
                                    onIdleAmount = {
                                        idleAmount = it
                                        saveIdleMinutes(SessionIdle.toMinutes(it.toIntOrNull() ?: 0, idleUnit))
                                    },
                                    idleUnit = idleUnit,
                                    onIdleUnit = {
                                        idleUnit = it
                                        saveIdleMinutes(SessionIdle.toMinutes(idleAmount.toIntOrNull() ?: 0, it))
                                    },
                                    onOpen = {
                                        showOpenAnother = false
                                        persistActiveMount(dirPath, entries, listTruncated)
                                        openVolumeWithFactors(
                                            path = path,
                                            password = password,
                                            pimText = pim,
                                            useTextPassword = useTextPassword,
                                            keyfileUris = keyfileUris,
                                            useBackupHeader = useBackupHeader,
                                            readOnly = readOnlyOpen,
                                            trueCryptMode = trueCryptMode,
                                            protectHidden = protectHidden,
                                            hiddenPassword = hiddenProtectPassword,
                                            hiddenPimText = hiddenProtectPim,
                                            onHandle = { handle = it },
                                            onEntries = { entries = it },
                                            onStatus = { status = it }
                                        )
                                    },
                                    onCancel = onCancel
                                )
                            }
                            if (tab == 2) {
                            VaultPane(
                                modifier = Modifier.weight(1f),
                                dirPath = dirPath,
                                entries = entries,
                                selectedNames = selectedNames,
                                truncated = listTruncated,
                                busy = busy,
                                mounts = mountedVolumes,
                                activeMount = activeMountIndex,
                                readOnly = mountedVolumes.getOrNull(activeMountIndex)?.readOnly == true,
                                onSelectMount = { index ->
                                    showOpenAnother = false
                                    persistActiveMount(dirPath, entries, listTruncated)
                                    activeMountIndex = index
                                    val v = mountedVolumes[index]
                                    handle = v.handle
                                    dirPath = v.dirPath
                                    entries = v.entries
                                    listTruncated = v.truncated
                                    selectedNames = emptySet()
                                    // Header tools and Volume properties follow the
                                    // slot on screen, not the last volume opened (#68).
                                    aimAtMount(v)
                                },
                                onDismountMount = { dismountMountedAt(it) },
                                onOpenAnother = { showOpenAnother = true },
                                hashResult = hashResult,
                                canTransfer = mountedVolumes.size > 1,
                                onCopyToVolume = { transferMove = false },
                                onMoveToVolume = { transferMove = true },
                                onUp = {
                                    navigateTo(handle, parentDir(dirPath))
                                },
                                onGoToPath = { target ->
                                    navigateTo(handle, target)
                                },
                                onOpen = { entry ->
                                    if (entry.isDir) {
                                        val next = joinDir(dirPath, entry.name)
                                        if (next == null) {
                                            selectedNames = emptySet()
                                            status = EntryName.REFUSED
                                        } else {
                                            navigateTo(handle, next)
                                        }
                                    } else {
                                        hashResult = ""
                                        selectedNames = if (entry.name in selectedNames) {
                                            selectedNames - entry.name
                                        } else {
                                            selectedNames + entry.name
                                        }
                                    }
                                },
                                onPreview = {
                                    val files = entries.filter { it.name in selectedNames && !it.isDir }
                                    if (!BuildConfig.ENABLE_IN_APP_PREVIEW) {
                                        status = "In-app preview is off in this build."
                                    } else if (files.size != 1) {
                                        status = "Tap one file, then View in app. Preview stays inside VC Port (not VLC or Files)."
                                    } else {
                                        startInAppPreview(handle, dirPath, files[0]) { status = it }
                                    }
                                },
                                onShare = { files ->
                                    shareVaultFiles(handle, dirPath, files) { status = it }
                                },
                                onCopyFromDevice = {
                                    beginShare()
                                    pendingFromDeviceMove = false
                                    copyFromDevicePicker.launch(arrayOf("*/*"))
                                },
                                onMoveFromDevice = {
                                    beginShare()
                                    pendingFromDeviceMove = true
                                    copyFromDevicePicker.launch(arrayOf("*/*"))
                                },
                                onCopyToDevice = {
                                    val files = entries.filter { it.name in selectedNames && !it.isDir }
                                    if (files.isEmpty()) {
                                        status = "Tap one or more files in the volume, then Copy to device."
                                    } else {
                                        beginShare()
                                        pendingSaveMove = false
                                        if (files.size == 1) {
                                            pendingSaveName = files[0].name
                                            saveToDevicePicker.launch(files[0].name)
                                        } else {
                                            pendingExportNames = files.map { it.name }
                                            saveToFolderPicker.launch(null)
                                        }
                                    }
                                },
                                onMoveToDevice = {
                                    val files = entries.filter { it.name in selectedNames && !it.isDir }
                                    if (files.isEmpty()) {
                                        status = "Tap one or more files in the volume, then Move to device."
                                    } else {
                                        beginShare()
                                        pendingSaveMove = true
                                        if (files.size == 1) {
                                            pendingSaveName = files[0].name
                                            saveToDevicePicker.launch(files[0].name)
                                        } else {
                                            pendingExportNames = files.map { it.name }
                                            saveToFolderPicker.launch(null)
                                        }
                                    }
                                },
                                onNewFolder = {
                                    namePrompt = "New folder"
                                    namePromptValue = ""
                                },
                                onRename = {
                                    val entry = entries.firstOrNull { it.name in selectedNames }
                                    if (entry == null) {
                                        status = "Tap a file or folder, then Rename."
                                    } else {
                                        namePrompt = "Rename"
                                        namePromptValue = entry.name
                                    }
                                },
                                onDelete = {
                                    val entry = entries.firstOrNull { it.name in selectedNames }
                                    if (entry == null) {
                                        status = "Tap a file or folder, then Delete."
                                    } else {
                                        deleteVaultEntry(handle, dirPath, entry, { entries = it }, { status = it })
                                    }
                                },
                                onProperties = {
                                    val entry = entries.firstOrNull { it.name in selectedNames }
                                        ?: entries.firstOrNull()
                                    if (entry == null) {
                                        status = "This folder is empty."
                                    } else {
                                        status = formatEntryProperties(entry)
                                    }
                                },
                                onHashSelected = {
                                    val files = entries.filter { it.name in selectedNames && !it.isDir }
                                    if (files.isEmpty()) {
                                        status = "Tap a file, then SHA-256 in volume."
                                    } else {
                                        hashVaultFiles(handle, dirPath, files) { status = it }
                                    }
                                },
                                onWipeFreeSpace = {
                                    wipeFreeSpace(handle, dirPath, { entries = it }, { status = it })
                                },
                                shareWithFiles = shareWithFiles,
                                onShareWithFiles = {
                                    shareWithFiles = it
                                    OtgMountShare.shareWithFiles = it
                                    refreshDocumentRoots()
                                    status = if (it) {
                                        "Unlocked volume is in the Files app until you turn this off, dismount, or the screen locks."
                                    } else {
                                        "Files app no longer shows this volume."
                                    }
                                },
                                onSelectAll = {
                                    hashResult = ""
                                    val files = entries.filter { !it.isDir }.map { it.name }.toSet()
                                    selectedNames = if (files.isNotEmpty() && selectedNames.containsAll(files)) {
                                        emptySet()
                                    } else {
                                        files
                                    }
                                },
                                onMore = {
                                    loadDir(handle, dirPath, { entries = it }, { status = it }, append = true)
                                }
                            )
                            if (showOpenAnother) {
                                Dialog(
                                    onDismissRequest = { showOpenAnother = false },
                                    properties = DialogProperties(usePlatformDefaultWidth = false)
                                ) {
                                    androidx.compose.material3.Surface(
                                        modifier = Modifier
                                            .fillMaxWidth(0.96f)
                                            .fillMaxHeight(0.92f)
                                            .testTag("mounted_open_dialog"),
                                        shape = MaterialTheme.shapes.large,
                                        tonalElevation = 6.dp
                                    ) {
                                        Column(
                                            Modifier
                                                .fillMaxSize()
                                                .padding(12.dp)
                                        ) {
                                            Text("Open volume", style = MaterialTheme.typography.titleMedium)
                                            Column(
                                                Modifier
                                                    .weight(1f)
                                                    .verticalScroll(rememberScrollState())
                                            ) {
                                                BindOpenVolumeForm(
                                                    mountedSlot = true,
                                                    onCancel = { showOpenAnother = false }
                                                )
                                            }
                                        }
                                    }
                                }
                            }
                            } else {
                            Column(
                                Modifier
                                    .weight(1f)
                                    .verticalScroll(tabScroll)
                                    .padding(horizontal = 16.dp, vertical = 10.dp),
                                verticalArrangement = Arrangement.spacedBy(8.dp)
                            ) {
                                when (tab) {
                                    1 -> {
                                        CreateVolumePane(
                                            busy = busy,
                                            onPickBasket = {
                                                holdLockForPicker()
                                                basketPicker.launch(arrayOf("*/*"))
                                            },
                                            onPickKeyfiles = {
                                                holdLockForPicker()
                                                keyfilePicker.launch(arrayOf("*/*"))
                                            },
                                            onPickHiddenKeyfiles = {
                                                holdLockForPicker()
                                                hiddenKeyfilePicker.launch(arrayOf("*/*"))
                                            },
                                            onSaveGeneratedKeyfile = { file, name ->
                                                pendingExportFile = file
                                                holdLockForPicker()
                                                window.decorView.post {
                                                    holdLockForPicker()
                                                    toolSaver.launch(name)
                                                }
                                            },
                                            onSaveCreatedVolume = { name ->
                                                holdLockForPicker()
                                                window.decorView.post {
                                                    holdLockForPicker()
                                                    createSaver.launch(name)
                                                }
                                            }
                                        )
                                    }
                                    3 -> {
                                        ToolsPane(
                                            busy = busy,
                                            path = path,
                                            password = password,
                                            pim = pim,
                                            useTextPassword = useTextPassword,
                                            keyfileUris = keyfileUris,
                                            useBackupHeader = useBackupHeader,
                                            headerKdf = headerKdf,
                                            onHeaderKdf = { headerKdf = it },
                                            handle = handle,
                                            onHandle = { handle = it },
                                            onEntries = { entries = it },
                                            skin = skin,
                                            onSkin = { skin = it },
                                            onPickRestoreHeader = {
                                                holdLockForPicker()
                                                restoreHeaderPicker.launch(arrayOf("*/*"))
                                            },
                                            onPickKeyfiles = {
                                                holdLockForPicker()
                                                keyfilePicker.launch(arrayOf("*/*"))
                                            },
                                            onSaveGeneratedKeyfile = { file, name ->
                                                pendingExportFile = file
                                                holdLockForPicker()
                                                window.decorView.post {
                                                    holdLockForPicker()
                                                    toolSaver.launch(name)
                                                }
                                            }
                                        )
                                    }
                                    else -> {
                                        BindOpenVolumeForm(mountedSlot = false, onCancel = null)
                                    }
                                }
                            }
                        }
                    }
                }
            if (namePrompt != null) {
                AlertDialog(
                    onDismissRequest = { namePrompt = null },
                    title = { Text(namePrompt ?: "") },
                    text = {
                        OutlinedTextField(
                            namePromptValue,
                            { namePromptValue = it },
                            label = { Text("Name") },
                            modifier = Modifier.testTag("name_prompt"),
                            singleLine = true
                        )
                    },
                    confirmButton = {
                        TextButton(
                            onClick = {
                                val title = namePrompt
                                val typed = namePromptValue.trim()
                                namePrompt = null
                                if (typed.isEmpty()) {
                                    status = "Name is empty."
                                } else if (title == "New folder") {
                                    mkdirInVolume(handle, dirPath, typed, { entries = it }, { status = it })
                                } else if (title == "Rename") {
                                    val entry = entries.firstOrNull { it.name in selectedNames }
                                    if (entry == null) status = "Tap a file or folder, then Rename."
                                    else renameVaultEntry(handle, dirPath, entry, typed, { entries = it }, { status = it })
                                }
                            },
                            modifier = Modifier.testTag("name_prompt_ok")
                        ) { Text("OK") }
                    },
                    dismissButton = {
                        TextButton(onClick = { namePrompt = null }) { Text("Cancel") }
                    }
                )
            }
            previewFile?.let { file ->
                InAppPreviewDialog(
                    file = file,
                    name = previewName,
                    onClose = {
                        InAppPreview.wipe(this@MainActivity)
                        previewFile = null
                        previewName = ""
                    }
                )
            }
            if (transferMove != null) {
                val others = mountedVolumes.filterIndexed { i, _ -> i != activeMountIndex }
                AlertDialog(
                    onDismissRequest = { transferMove = null },
                    title = { Text(if (transferMove == true) "Move to volume" else "Copy to volume") },
                    text = {
                        Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                            Text("Selected files land in the folder last opened on that volume.")
                            others.forEach { dest ->
                                OutlinedButton(
                                    onClick = {
                                        val move = transferMove == true
                                        transferMove = null
                                        val files = entries.filter { it.name in selectedNames && !it.isDir }
                                        if (files.isEmpty()) {
                                            status = "Tap one or more files, then Copy to volume or Move to volume."
                                        } else {
                                            transferBetweenVolumes(
                                                srcHandle = handle,
                                                srcDir = dirPath,
                                                files = files,
                                                dest = dest,
                                                move = move,
                                                onSrcEntries = { entries = it },
                                                onStatus = { status = it }
                                            )
                                        }
                                    },
                                    modifier = Modifier.fillMaxWidth().testTag("transfer_dest")
                                ) { Text(dest.label) }
                            }
                        }
                    },
                    confirmButton = {},
                    dismissButton = {
                        TextButton(onClick = { transferMove = null }) { Text("Cancel") }
                    }
                )
            }
                WorkOverlay(
                    visible = busy,
                    title = overlayTitle.ifEmpty { status },
                    percent = overlayPercent,
                    jobs = transferJobs,
                    eta = transferEta,
                    onCancelQueue = { transferQueue.requestCancel() }
                )
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        handleIncoming(intent)
    }

    override fun onDestroy() {
        PanicBus.unregister(panicTarget)
        // The next activity instance cannot see these handles. Close them now so
        // keys do not stay in RAM with no UI left to dismount them (Files-app
        // sharing on, a file picker open across a rotation, or a task still
        // running). vc_close_all cancels a running copy before closing.
        if (mountedVolumesState.value.isNotEmpty() || NativeBridge.isOpen(handleState.value)) {
            transferQueue.requestCancel()
            hideFromFilesApp()
            closeAllForPanic()
        }
        usbPermissionReceiver?.let {
            try {
                unregisterReceiver(it)
            } catch (_: Exception) {
            }
        }
        usbPermissionReceiver = null
        usbDetachReceiver?.let {
            try {
                unregisterReceiver(it)
            } catch (_: Exception) {
            }
        }
        usbDetachReceiver = null
        screenOffReceiver?.let {
            try {
                unregisterReceiver(it)
            } catch (_: Exception) {
            }
        }
        screenOffReceiver = null
        driveEjectReceiver?.let {
            try {
                unregisterReceiver(it)
            } catch (_: Exception) {
            }
        }
        driveEjectReceiver = null
        idleHandler.removeCallbacks(idleRunnable)
        pendingOtgScsi?.close()
        pendingOtgScsi = null
        pendingOtgFile = null
        releaseAllContainerPfds()
        releaseInPlacePick()
        super.onDestroy()
    }

    override fun onResume() {
        super.onResume()
        recheckUsbSlots()
        window.decorView.post {
            if (!busyState.value) {
                suppressLock = false
            }
        }
    }

    /**
     * #13: Home / Recents while work is running. The leave is queued, not
     * skipped: [endWork] runs it if the app is still in the background when
     * the work finishes. Coming back to the app first cancels it.
     */
    private var leaveDeferred = false
    private val leaveHandler = Handler(Looper.getMainLooper())

    override fun onStart() {
        super.onStart()
        leaveDeferred = false
    }

    override fun onStop() {
        super.onStop()
        if (suppressLock) {
            return
        }
        if (busyState.value) {
            leaveDeferred = true
            return
        }
        leaveNow()
    }

    private fun leaveNow() {
        // The user ticked Allow Files app. Keep the unlocked volume open so the
        // system Files app can browse it. Screen lock, idle, Dismount, and Panic
        // still close it. Sharing off returns to dismount-on-leave.
        if (OtgMountShare.shareWithFiles && mountedVolumesState.value.isNotEmpty()) {
            refreshDocumentRoots()
            return
        }
        dismountOnLeave()
    }

    /** The queued leave from [onStop], once the work that held it has ended. */
    private fun runDeferredLeave() {
        if (!leaveDeferred || busyState.value || suppressLock) return
        leaveDeferred = false
        // Back in front before the work ended: nothing to do.
        if (lifecycle.currentState.isAtLeast(androidx.lifecycle.Lifecycle.State.STARTED)) return
        leaveNow()
    }

    internal fun persistActiveMount(dirPath: String, entries: List<VaultEntry>, truncated: Boolean) {
        val list = mountedVolumesState.value.toMutableList()
        val i = activeMountIndexState.intValue
        if (i in list.indices) {
            list[i] = list[i].copy(dirPath = dirPath, entries = entries, truncated = truncated)
            mountedVolumesState.value = list
        }
    }

    private data class MountSaveOutcome(
        val saved: Boolean,
        val hadSource: Boolean,
        val label: String
    )

    /** Point the container globals (header tools, save, share) at [vol]. */
    private fun aimAtMount(vol: MountedVolume) {
        pathState.value = vol.path
        containerUriState.value = mountSourceUri(vol)
        containerLabelState.value = vol.label
    }

    private fun mountSourceUri(vol: MountedVolume): Uri? {
        val key = vol.uriKey
        return when {
            key.startsWith("content:") || key.startsWith("file:") -> Uri.parse(key)
            else -> null
        }
    }

    private fun shouldWriteBack(vol: MountedVolume): Boolean {
        if (vol.readOnly || InPlace.isPath(vol.path)) return false
        if (OtgBlockStore.isPath(vol.path)) return false
        if (!nativePathIsInternal(vol.path)) return false
        val uri = mountSourceUri(vol) ?: return false
        if (uri.scheme == "file") {
            val p = uri.path ?: return false
            return File(p).absolutePath != File(vol.path).absolutePath
        }
        return uri.scheme == "content"
    }

    /** Returns false when a USB slot's final cache flush failed (stick gone or I/O error). */
    private fun releaseMountedResources(vol: MountedVolume): Boolean {
        val usbOk = if (OtgBlockStore.isPath(vol.path)) OtgBlockStore.release(vol.path) else true
        liveContainerPfds.remove(vol.handle)?.let {
            try {
                it.close()
            } catch (_: Exception) {
            }
        }
        return usbOk
    }

    private fun saveMountedContainer(vol: MountedVolume): MountSaveOutcome {
        if (NativeBridge.isOpen(vol.handle)) NativeBridge.closeVolume(vol.handle)
        if (OtgBlockStore.isPath(vol.path)) {
            // Raw USB: writes went straight to the stick. The release flushes its
            // cache; a failure means the last writes may not be on it.
            val flushed = releaseMountedResources(vol)
            return MountSaveOutcome(saved = flushed || vol.readOnly, hadSource = !vol.readOnly, label = vol.label)
        }
        if (!shouldWriteBack(vol)) {
            releaseMountedResources(vol)
            return MountSaveOutcome(saved = true, hadSource = false, label = vol.label)
        }
        val ok = writeBackMountedCache(vol, flush = false)
        if (ok && nativePathIsInternal(vol.path)) {
            Hardening.wipeFile(File(vol.path))
            containerFingerprints.remove(vol.path)
            lastSaveBack.remove(vol.path)
        } else if (!ok) {
            keepUnsaved(vol)
        }
        releaseMountedResources(vol)
        return MountSaveOutcome(saved = ok, hadSource = true, label = vol.label)
    }

    private fun writeBackMountedCache(vol: MountedVolume, flush: Boolean): Boolean {
        if (!shouldWriteBack(vol)) return true
        if (flush && NativeBridge.isOpen(vol.handle)) NativeBridge.flushVolume(vol.handle)
        val file = File(vol.path)
        val uri = mountSourceUri(vol)
        if (!file.isFile || uri == null) return false
        val r = saveCacheToUri(file, uri, containerFingerprints[vol.path])
        lastSaveBack[vol.path] = r
        return r == SaveBack.SAVED
    }

    /** #55: a change is only "done" once the picked file has it; say so when it does not. */
    private fun withSaveWarning(base: String, saveWarning: String?): String =
        if (saveWarning != null) "$base $saveWarning" else base

    private fun autoSaveSaveWarning(handles: Set<Long>): String? {
        val failedLabels = handles.mapNotNull { handle ->
            val vol = mountedVolumesState.value.firstOrNull { it.handle == handle } ?: return@mapNotNull null
            if (!shouldWriteBack(vol)) return@mapNotNull null
            if (writeBackMountedCache(vol, flush = true)) return@mapNotNull null
            vol.label
        }
        return MountReport.saveFailure(failedLabels)
    }

    private fun saveAllMountedSync(): List<MountSaveOutcome> {
        return mountedVolumesState.value.map { saveMountedContainer(it) }
    }

    private fun dismountStatusMessage(label: String, remaining: Int, outcome: MountSaveOutcome?): String {
        return MountReport.dismount(
            label,
            remaining,
            outcome?.hadSource == true,
            outcome?.saved == true
        )
    }

    private fun clearMountedVolumeState() {
        OtgMountShare.shareWithFiles = false
        mountedVolumesState.value = emptyList()
        activeMountIndexState.intValue = 0
        handleState.value = 0L
        entriesState.value = emptyList()
        dirPathState.value = ""
        listTruncatedState.value = false
        previewFileState.value = null
        previewNameState.value = ""
        liveContainerPfds.clear()
        pendingOtgScsi?.close()
        pendingOtgScsi = null
        pendingOtgFile = null
        InAppPreview.wipe(this)
        refreshDocumentRoots()
    }

    private fun finishDismountAt(index: Int, victim: MountedVolume, outcome: MountSaveOutcome) {
        val list = mountedVolumesState.value.toMutableList()
        val idx = list.indexOfFirst { it.handle == victim.handle }
        if (idx < 0) return
        list.removeAt(idx)
        mountedVolumesState.value = list
        hashResultState.value = ""
        if (list.isEmpty()) {
            activeMountIndexState.intValue = 0
            handleState.value = 0L
            entriesState.value = emptyList()
            dirPathState.value = ""
            listTruncatedState.value = false
            completeSessionReset(
                dismountStatusMessage(victim.label, 0, outcome) +
                    " Session cleared."
            )
            refreshDocumentRoots()
            return
        }
        val active = activeMountIndexState.intValue
        val next = when {
            idx < active -> (active - 1).coerceIn(0, list.lastIndex)
            idx == active -> active.coerceIn(0, list.lastIndex)
            else -> active
        }
        activeMountIndexState.intValue = next
        val v = list[next]
        aimAtMount(v)
        handleState.value = v.handle
        dirPathState.value = v.dirPath
        entriesState.value = v.entries
        listTruncatedState.value = v.truncated
        statusState.value = dismountStatusMessage(victim.label, list.size, outcome)
        refreshDocumentRoots()
    }

    private fun dismountMountedAt(index: Int) {
        persistActiveMount(dirPathState.value, entriesState.value, listTruncatedState.value)
        val snapshot = mountedVolumesState.value
        if (index !in snapshot.indices) return
        val victim = snapshot[index]
        if (shouldWriteBack(victim)) {
            beginWork("Saving and dismounting ${victim.label}…")
            Thread {
                val outcome = saveMountedContainer(victim)
                runOnUiThread {
                    endWork()
                    finishDismountAt(index, victim, outcome)
                }
            }.start()
        } else {
            val outcome = saveMountedContainer(victim)
            finishDismountAt(index, victim, outcome)
        }
    }

    internal fun closeMountedVolume() {
        for (vol in mountedVolumesState.value) {
            if (NativeBridge.isOpen(vol.handle)) NativeBridge.closeVolume(vol.handle)
        }
        liveContainerPfds.values.forEach {
            try {
                it.close()
            } catch (_: Exception) {
            }
        }
        liveContainerPfds.clear()
        mountedVolumesState.value.forEach { vol ->
            if (OtgBlockStore.isPath(vol.path)) OtgBlockStore.release(vol.path)
        }
        clearMountedVolumeState()
    }

    /**
     * Home / Recents: close a mounted volume so plaintext is not sitting in RAM.
     * Keep the Create wizard (generated passwords, nested checkbox, cipher/KDF/PIM,
     * basket, size) so Copy once can be pasted into Notes
     * and creation can continue. Dismount and Panic wipe still call [lockSession].
     */
    private fun dismountOnLeave() {
        transferQueue.requestCancel()
        val wasOpen = NativeBridge.isOpen(handleState.value) || mountedVolumesState.value.isNotEmpty()
        val failedLabels = if (wasOpen) {
            saveAllMountedSync().filter { it.hadSource && !it.saved }.map { it.label }
        } else {
            emptyList()
        }
        clearMountedVolumeState()
        // Keep no file on a drive open in the background. Open volume opens it again.
        releaseInPlacePick()
        lastPlainFilesState.value.forEach { Hardening.wipeFile(it) }
        lastPlainFilesState.value = emptyList()
        passwordState.value = ""
        hiddenProtectPasswordState.value = ""
        newPasswordState.value = ""
        pimState.value = "0"
        hiddenProtectPimState.value = "0"
        newPimState.value = "0"
        forgetUnlock()
        val next = MountLeave.status(
            wasOpen,
            failedLabels,
            statusState.value.startsWith("Panic")
        )
        if (next != null) statusState.value = next
    }

    /**
     * After a successful CreateDocument save: forget create/open secrets, drop
     * the selected container, and wipe the app-cache copy. The user picks the
     * saved file with Choose container. Cancelling the save picker must not
     * call this.
     */
    private fun discardPendingCreate() {
        val pending = pendingCreatedPathState.value
        if (pending.isNotEmpty() && nativePathIsInternal(pending)) {
            Hardening.wipeFile(File(pending))
        }
        pendingCreatedPathState.value = ""
        statusState.value =
            "Save cancelled. The unsaved volume was removed from app cache. Nothing is selected — choose a container or create again."
    }

    /**
     * Create just saved over [uri]. A slot still mounted from that document
     * would later save its old cache over the new volume (#79), so close it
     * without write-back and wipe its cache. Unsaved entries for that
     * document go too. Returns the closed slots' labels.
     */
    private fun dropSlotsSavingTo(uri: Uri): List<String> {
        val key = uri.toString()
        val victims = mountedVolumesState.value.filter { it.uriKey == key }
        for (v in victims) {
            if (NativeBridge.isOpen(v.handle)) NativeBridge.closeVolume(v.handle)
            releaseMountedResources(v)
            if (nativePathIsInternal(v.path)) Hardening.wipeFile(File(v.path))
            containerFingerprints.remove(v.path)
            lastSaveBack.remove(v.path)
            finishDismountAt(-1, v, MountSaveOutcome(saved = false, hadSource = false, label = v.label))
        }
        unsavedContainersState.value.filter { it.uriKey == key }.forEach { forgetUnsaved(it) }
        return victims.map { it.label }
    }

    internal fun wipeCreateSecrets(statusMessage: String = "") {
        val keys = keyfileUrisState.value + hiddenKeyfileUrisState.value
        keys.forEach { uri ->
            if (uri.scheme == "file") {
                uri.path?.let { Hardening.wipeFile(File(it)) }
            }
        }
        Hardening.wipeDir(File(cacheDir, "keyfiles"))
        val cachePath = pendingCreatedPathState.value.ifEmpty { pathState.value }
        // Never wipe a cache a mounted slot still uses (#67 on Android).
        val inUse = mountedVolumesState.value.any { File(it.path).absolutePath == File(cachePath).absolutePath }
        if (cachePath.isNotEmpty() && !inUse && nativePathIsInternal(cachePath)) {
            Hardening.wipeFile(File(cachePath))
        }
        completeSessionReset(statusMessage)
    }

    /** Full UI + RAM reset after create save or when every mount slot is empty. */
    private fun completeSessionReset(statusMessage: String) {
        wipeRamSecrets()
        releaseInPlacePick()
        pathState.value = ""
        containerUriState.value = null
        containerLabelState.value = ""
        incomingState.value = null
        pendingCreatedPathState.value = ""
        selectedNamesState.value = emptySet()
        hashResultState.value = ""
        pimEstimateResultState.value = ""
        tabState.intValue = 0
        sessionResetPulseState.intValue++
        clearTransferQueue()
        if (statusMessage.isNotEmpty() && !statusState.value.startsWith("Panic")) {
            statusState.value = statusMessage
        }
    }

    private fun wipeRamSecrets() {
        createPasswordState.value = ""
        createHiddenPasswordState.value = ""
        hiddenProtectPasswordState.value = ""
        newPasswordState.value = ""
        passwordState.value = ""
        pimState.value = "0"
        createPimState.value = "0"
        createHiddenPimState.value = "0"
        newPimState.value = "0"
        hiddenProtectPimState.value = "0"
        forgetUnlock()
        keyfileUrisState.value = emptyList()
        headerKeyfileUrisState.value = emptyList()
        hiddenKeyfileUrisState.value = emptyList()
        useBackupHeaderState.value = false
        readOnlyOpenState.value = false
        trueCryptModeState.value = false
        protectHiddenState.value = false
        basketHashesState.value = emptyMap()
        basketUrisState.value = emptyList()
        lastPlainFilesState.value.forEach { Hardening.wipeFile(it) }
        lastPlainFilesState.value = emptyList()
        resetCreateWizard()
    }

    private fun resetCreateWizard() {
        createCipherState.value = NativeBridge.DEFAULT_CIPHER
        createKdfState.value = NativeBridge.DEFAULT_KDF
        createFilesystemState.value = "FAT"
        createFullFormatState.value = false
        createFileNameState.value = "volume.hc"
        createSizeAmountState.value = "16"
        createSizeUnitState.value = SizeUnit.MiB
        createHiddenState.value = false
        createHiddenSizeAmountState.value = "4"
        createHiddenSizeUnitState.value = SizeUnit.MiB
        entropyPercentState.intValue = 0
        NativeBridge.resetEntropy()
    }

    /**
     * Full closer: idle, screen-lock, Tools wipe-cache, Dismount.
     * Home / Recents uses [dismountOnLeave] so Create can continue. Panic adds
     * [Hardening.panic] after lock. Do not grow a fifth path.
     */
    internal fun closeOpenVolumes(reason: String) {
        transferQueue.requestCancel()
        if (NativeBridge.isOpen(handleState.value) || mountedVolumesState.value.isNotEmpty()) {
            beginWork(reason)
            NativeBridge.setProgress(100, reason)
        }
        lockSession(finishStatus = reason)
    }

    private fun lockSession(
        finishStatus: String =
            "Dismounted. Session cleared."
    ) {
        // #60: a copied generated password does not outlive the session.
        SensitiveClipboard.forgetOwn(this)
        val volumes = mountedVolumesState.value
        val saving = volumes.isNotEmpty()
        if (saving && !busyState.value) beginWork("Saving and dismounting…")
        Thread {
            val failedLabels = volumes.mapNotNull { vol ->
                val outcome = saveMountedContainer(vol)
                if (outcome.hadSource && !outcome.saved) outcome.label else null
            }
            val reported = MountReport.lockStatus(finishStatus, failedLabels)
            runOnUiThread {
                clearMountedVolumeState()
                releasePendingPfd()
                if (saving) endWork()
                Hardening.wipeSessionFiles(this)
                completeSessionReset(reported)
            }
        }.start()
    }

    /**
     * Fast order: stop copies, hide volumes from the Files app, close volumes
     * (keys leave RAM), clear typed secrets, then unlink leftovers. Zero
     * overwrite of leftovers runs on a background thread after this returns.
     * No copy back to the picked file: unsaved changes are dropped on purpose.
     */
    private fun panicWipe() {
        transferQueue.requestCancel()
        hideFromFilesApp()
        closeAllForPanic()
        OtgBlockStore.releaseAll(flush = false)
        forgetUsbDevices()
        // Hardening.panic wipes the cache copies themselves.
        unsavedContainersState.value = emptyList()
        containerFingerprints.clear()
        lastSaveBack.clear()
        saveAsCopyTarget = null
        releasePendingPfd()
        clearTransferQueue()
        wipeRamSecrets()
        basketUrisState.value = emptyList()
        Hardening.panic(this)
    }

    /** Unpublish Files-app roots before any handle closes, so the provider cannot reach a closed volume. */
    private fun hideFromFilesApp() {
        OtgMountShare.shareWithFiles = false
        OtgMountShare.publish(emptyList())
        OtgMountShare.notify(this)
    }

    /**
     * The one place panic and onDestroy close every volume. Close waits for or
     * cancels a running copy once the per-volume lock lands in native code.
     */
    private fun closeAllForPanic() {
        // Cancel every running copy/wipe and close every live native volume at
        // once, including any handle this activity no longer lists. Then drop
        // our own bookkeeping; vc_close on an already-closed handle is a no-op.
        NativeBridge.closeAllVolumes()
        closeMountedVolume()
    }

    private val panicTarget: () -> Unit = {
        panicWipe()
        statusState.value = PANIC_DONE
    }

    private fun publishTransferQueue() {
        val gen = transferQueue.generation
        val jobs = transferQueue.snapshot()
        val eta = transferQueue.etaLabel()
        runOnUiThread {
            if (gen != transferQueue.generation) return@runOnUiThread
            transferJobsState.value = jobs
            transferEtaState.value = eta
        }
    }

    private fun clearTransferQueue() {
        val jobs = transferQueue.snapshot()
        if (jobs.isNotEmpty()) {
            lastTransferReportState.value = jobs.joinToString("\n") { "${it.name}=${it.state.label}" }
        }
        transferQueue.reset()
        transferJobsState.value = emptyList()
        transferEtaState.value = ""
    }

    internal fun beginWork(title: String = "", updateStatus: Boolean = true) {
        NativeBridge.resetProgress()
        if (updateStatus && title.isNotEmpty()) statusState.value = title
        busyState.value = true
    }

    internal fun endWork() {
        NativeBridge.resetProgress()
        busyState.value = false
        if (pendingUsbLoss.isNotEmpty()) window.decorView.post { closeLostUsbVolumes() }
        if (leaveDeferred) leaveHandler.post { runDeferredLeave() }
    }

    private fun uriLength(uri: Uri): Long {
        try {
            contentResolver.query(uri, arrayOf(OpenableColumns.SIZE), null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val idx = cursor.getColumnIndex(OpenableColumns.SIZE)
                    if (idx >= 0) {
                        val n = cursor.getLong(idx)
                        if (n > 0L) return n
                    }
                }
            }
        } catch (_: Exception) {
        }
        try {
            contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                if (pfd.statSize > 0L) return pfd.statSize
            }
        } catch (_: Exception) {
        }
        if (uri.scheme == "file") {
            val path = uri.path ?: return -1L
            val n = File(path).length()
            if (n > 0L) return n
        }
        return -1L
    }

    internal fun volumeBytesForBasket(askedBytes: Long, uris: List<Uri>, hiddenBytes: Long): Long {
        var payload = 0L
        for (uri in uris) {
            val n = uriLength(uri)
            payload += if (n > 0) n else 1L shl 20
        }
        val overhead = if (uris.isEmpty()) 0L else 5L shl 20
        val need = payload + overhead + hiddenBytes
        var bytes = maxOf(askedBytes, need, SizeUnits.MIN_VOLUME)
        if (hiddenBytes > 0) bytes = maxOf(bytes, hiddenBytes * 2 + SizeUnits.MIN_VOLUME)
        return bytes
    }

    internal fun basketSummary(uris: List<Uri>, hiddenBytes: Long = 0L): String {
        var bytes = 0L
        var unknown = false
        for (uri in uris) {
            val n = uriLength(uri)
            if (n > 0) bytes += n else unknown = true
        }
        val size = if (unknown && bytes == 0L) "size unknown" else SizeUnits.formatBytes(bytes)
        val files = if (uris.size == 1) "1 file" else "${uris.size} files"
        val need = volumeBytesForBasket(SizeUnits.MIN_VOLUME, uris, hiddenBytes)
        return "$files, about $size. Volume will be at least ${SizeUnits.formatBytes(need)}."
    }

    private fun uniqueDestName(raw: String, used: MutableSet<String>): String {
        var name = ShareHelper.safeName(raw).ifEmpty { "file" }
        if (name !in used) {
            used += name
            return name
        }
        val dot = name.lastIndexOf('.')
        val stem = if (dot > 0) name.substring(0, dot) else name
        val ext = if (dot > 0) name.substring(dot) else ""
        var n = 2
        while (true) {
            val cand = "$stem-$n$ext"
            if (cand !in used) {
                used += cand
                return cand
            }
            n++
        }
    }

    private fun importUriIntoVolume(handle: Long, uri: Uri, usedNames: MutableSet<String>): String? {
        val display = ShareHelper.displayName(this, uri) ?: "file"
        val name = uniqueDestName(display, usedNames)
        var cache: File? = null
        return try {
            val outFile = copyUriForNativeImport(uri, name, "Copying $name into volume")?.file
                ?: return "Could not read $display. Pick it again from Files."
            cache = outFile
            val rc = NativeBridge.importFile(handle, "/", outFile.absolutePath, name)
            if (rc == 0) null else importErrorMessage(name, rc, handle)
        } catch (_: Exception) {
            "Could not copy $display into the volume."
        } finally {
            cache?.let { KeyfileIo.wipe(it) }
        }
    }

    private fun copyStreamProgress(
        input: InputStream,
        output: OutputStream,
        total: Long,
        phase: String
    ) {
        val buf = ByteArray(64 * 1024)
        var copied = 0L
        var last = -1
        while (true) {
            val n = input.read(buf)
            if (n <= 0) break
            output.write(buf, 0, n)
            copied += n
            val pct = if (total > 0) ((copied * 100L) / total).toInt().coerceIn(0, 100) else -1
            if (pct != last) {
                last = pct
                NativeBridge.setProgress(pct, phase)
            }
        }
    }

    /**
     * A phone file copied into cache for native import. [complete] is true only
     * when the provider reported a size and exactly that many bytes were read,
     * so the original may be deleted after a Move (#83).
     */
    private class ImportCopy(val file: File, val complete: Boolean)

    /** Native File::Open cannot reopen a SAF `/proc/self/fd/N` path. Copy first. */
    private fun copyUriForNativeImport(uri: Uri, name: String, phase: String): ImportCopy? {
        val input = KeyfileIo.openReadable(this, uri) ?: return null
        val outFile = File(cacheDir, "from-device-${System.nanoTime()}-${ShareHelper.safeName(name)}")
        val expected = uriLength(uri)
        // #62: whatever happens below (IOException, OutOfMemoryError, a
        // provider crash), the plaintext copy is wiped unless it is handed
        // back to the caller, who wipes it in its own finally.
        var result: ImportCopy? = null
        try {
            input.use { src ->
                outFile.outputStream().use { dest ->
                    copyStreamProgress(src, dest, expected, phase)
                    dest.fd.sync()
                }
            }
            // A short (or long) read is not the file. Same rule as the
            // container copy in copyToCache: never import a partial copy.
            if (outFile.isFile && !(expected > 0L && outFile.length() != expected)) {
                result = ImportCopy(outFile, complete = expected > 0L)
            }
        } catch (_: Exception) {
            result = null
        } catch (_: OutOfMemoryError) {
            result = null
        } finally {
            if (result == null) KeyfileIo.wipe(outFile)
        }
        return result
    }

    internal fun createContainer(
        password: String,
        pimText: String,
        sizeBytes: Long,
        cipher: String,
        kdf: String,
        keyfileUris: List<Uri>,
        hidden: Boolean,
        hiddenPassword: String,
        hiddenPimText: String,
        hiddenSizeBytes: Long,
        hiddenKeyfileUris: List<Uri> = emptyList(),
        fileName: String,
        filesystem: String = "FAT",
        fullFormat: Boolean = false,
        entropyPercent: Int,
        basketUris: List<Uri> = emptyList(),
        onStatus: (String) -> Unit,
        onSaved: () -> Unit
    ) {
        if (password.isEmpty() && keyfileUris.isEmpty()) {
            onStatus("Type a volume password, or add a keyfile.")
            return
        }
        if (password.isNotEmpty() && password.length < 16 && keyfileUris.isEmpty()) {
            onStatus("Use Generate strong password, or type at least 16 characters. Nothing is saved.")
            return
        }
        if (entropyPercent < 100) {
            onStatus("Move your finger in the blank area until the randomness bar is full.")
            return
        }
        var nestedBytes = 0L
        if (hidden) {
            if (hiddenPassword.length < 16 && hiddenKeyfileUris.isEmpty()) {
                onStatus("Nested volume password must be at least 16 characters, and different from the outer password.")
                return
            }
            if (hiddenPassword.isNotEmpty() && hiddenPassword == password) {
                onStatus("Use a different password for the nested volume.")
                return
            }
            nestedBytes = hiddenSizeBytes
            if (nestedBytes < SizeUnits.MIN_VOLUME) {
                onStatus("Nested size must be at least 2 MiB and less than half the outer size, so the outer volume has room.")
                return
            }
        }
        if (basketUris.isEmpty() && (sizeBytes < SizeUnits.MIN_VOLUME || sizeBytes > SizeUnits.MAX_VOLUME)) {
            onStatus("Size must be at least 2 MiB and at most 64 GiB on this phone.")
            return
        }
        val bytes = volumeBytesForBasket(sizeBytes, basketUris, nestedBytes)
        if (bytes > SizeUnits.MAX_VOLUME) {
            onStatus("Basket is too large for a 64 GiB phone volume. Remove files.")
            return
        }
        SizeUnits.shortageInAppStorage(bytes, cacheDir.usableSpace)?.let {
            onStatus(it)
            return
        }
        if (hidden) {
            if (bytes < 8L * 1024L * 1024L) {
                onStatus("Nested volume needs an outer size of at least 8 MiB.")
                return
            }
            if (nestedBytes * 2 >= bytes) {
                onStatus("Nested size must be at least 2 MiB and less than half the outer size, so the outer volume has room.")
                return
            }
        }
        beginWork("Creating ${SizeUnits.formatBytes(bytes)} $cipher / $kdf volume…")
        Thread {
            val temps = mutableListOf<File>()
            val hiddenTemps = mutableListOf<File>()
            try {
                for (uri in keyfileUris) {
                    val copied = KeyfileIo.copyUri(this, uri)
                    if (copied == null) {
                        runOnUiThread {
                            endWork()
                            val name = ShareHelper.displayName(this, uri) ?: "keyfile"
                            onStatus("Could not read $name. Pick it again, or open it from the Files app with VC Port. Any file can be a keyfile.")
                        }
                        return@Thread
                    }
                    temps.add(copied)
                }
                if (hidden) {
                    for (uri in hiddenKeyfileUris) {
                        val copied = KeyfileIo.copyUri(this, uri)
                        if (copied == null) {
                            runOnUiThread {
                                endWork()
                                val name = ShareHelper.displayName(this, uri) ?: "keyfile"
                                onStatus("Could not read nested keyfile $name.")
                            }
                            return@Thread
                        }
                        hiddenTemps.add(copied)
                    }
                }
                val dest = File(cacheDir, ShareHelper.sanitizeDisguiseName(fileName))
                var fs = if (filesystem.equals("exFAT", ignoreCase = true)) "exFAT" else "FAT"
                if (bytes >= 4L * 1024L * 1024L * 1024L) fs = "exFAT"
                for (uri in basketUris) {
                    val n = uriLength(uri)
                    if (n > SizeUnits.FAT_MAX_FILE) fs = "exFAT"
                }
                val rc = NativeBridge.createVolume(
                    dest.absolutePath,
                    password,
                    Pim.value(pimText),
                    bytes,
                    cipher,
                    kdf,
                    temps.map { it.absolutePath }.toTypedArray(),
                    if (hidden) hiddenPassword else "",
                    Pim.value(hiddenPimText),
                    if (hidden) nestedBytes else 0L,
                    hiddenTemps.map { it.absolutePath }.toTypedArray(),
                    fs,
                    fullFormat
                )
                var packed = 0
                var packFail: String? = null
                if (rc == 0 && basketUris.isNotEmpty()) {
                    NativeBridge.setProgress(0, "Copying basket into volume")
                    val handle = NativeBridge.openVolume(
                        dest.absolutePath,
                        password,
                        Pim.value(pimText),
                        false,
                        temps.map { it.absolutePath }.toTypedArray(),
                        false,
                        false,
                        "",
                        0
                    )
                    if (!NativeBridge.isOpen(handle)) {
                        packFail = "Created the volume, but could not open it to copy the basket."
                    } else {
                        val used = mutableSetOf<String>()
                        for ((index, uri) in basketUris.withIndex()) {
                            NativeBridge.setProgress(
                                (index * 100) / basketUris.size,
                                "Copying into volume"
                            )
                            val err = importUriIntoVolume(handle, uri, used)
                            if (err != null) {
                                packFail = err
                                break
                            }
                            packed++
                        }
                        val proof = File(cacheDir, "BASKET.sha256")
                        proof.writeText(
                            basketUris.mapNotNull { uri ->
                                val name = ShareHelper.displayName(this, uri) ?: "file"
                                val hex = basketHashesState.value[uri.toString()]
                                    ?: BasketHash.sha256(this, uri)
                                hex?.let { "$it  $name" }
                            }.joinToString("\n") + "\n"
                        )
                        NativeBridge.importFile(handle, "/", proof.absolutePath, "BASKET.sha256")
                        Hardening.wipeFile(proof)
                        NativeBridge.closeVolume(handle)
                    }
                }
                runOnUiThread {
                    endWork()
                    if (rc != 0) {
                        val discarded = dest.exists()
                        if (discarded) Hardening.wipeFile(dest)
                        val extra = if (discarded) " The incomplete file was discarded. (code -9)" else ""
                        onStatus(createErrorMessage(rc) + extra)
                    } else {
                        pendingCreatedPathState.value = dest.absolutePath
                        var msg = "Created ${SizeUnits.formatBytes(bytes)} $cipher / $kdf $fs volume as ${dest.name} (standard VeraCrypt file; the name is only a disguise). Save a copy, then Open volume or Share encrypted. Same password, PIM, and keyfiles open it on a PC, Mac, or another phone — the extension is ignored."
                        if (packed > 0) {
                            msg += " Copied $packed file(s) from the basket into the volume. SHA-256 proof is BASKET.sha256 inside the volume."
                            if (packFail == null) {
                                basketUrisState.value = emptyList()
                                basketHashesState.value = emptyMap()
                            }
                        }
                        if (packFail != null) {
                            msg += " $packFail"
                        }
                        if (hidden) {
                            msg += " Nested volume is inside; open it with the nested password. Do not fill the outer volume."
                        }
                        onStatus(msg)
                        onSaved()
                    }
                }
            } catch (_: Exception) {
                val partial = File(cacheDir, ShareHelper.sanitizeDisguiseName(fileName))
                if (partial.exists()) Hardening.wipeFile(partial)
                runOnUiThread {
                    endWork()
                    onStatus("Create failed. The incomplete file was discarded. (code -9)")
                }
            } finally {
                temps.forEach { KeyfileIo.wipe(it) }
                hiddenTemps.forEach { KeyfileIo.wipe(it) }
            }
        }.start()
    }

    private fun coded(code: Int, message: String): String = "$message (code $code)"

    private fun createErrorMessage(rc: Int): String {
        return when (rc) {
            -4 -> coded(rc, "Missing path, password, or size.")
            -14 -> coded(rc, "The nested volume needs a different password or keyfiles than the outer volume. Nothing was written.")
            -6 -> coded(rc, "That cipher or KDF is not available in this build.")
            -5 -> coded(rc, "Not enough memory to create the volume.")
            -2 -> coded(rc, "Password or PIM was rejected.")
            -1 -> coded(rc, "Could not write the container file.")
            -3 -> coded(rc, "The volume could not be formatted.")
            -7 -> coded(rc, "VeraCrypt self-test failed. This build will not create a volume.")
            else -> "Create failed (code $rc)."
        }
    }

    internal fun headerErrorMessage(rc: Int): String {
        return when (rc) {
            -4 -> coded(rc, "Need a container path and at least a password or keyfile.")
            -2 -> coded(rc, "Wrong password, PIM, or keyfile mix.")
            -1 -> coded(rc, "Could not read or write the container. Close it first if it is open.")
            -3 -> coded(rc, "Not a VeraCrypt-compatible volume, or the header is damaged.")
            -6 -> coded(rc, "That KDF is not available in this build.")
            -5 -> coded(rc, "Not enough memory.")
            -7 -> coded(rc, "VeraCrypt self-test failed. This build will not change a header.")
            else -> "Header operation failed (code $rc)."
        }
    }

    private fun sessionHasKeyfile(uris: List<Uri>, file: File): Boolean {
        val path = file.absolutePath
        if (uris.any { it.scheme == "file" && it.path == path }) return true
        val bytes = KeyfileIo.readFileBytes(file) ?: return false
        for (uri in uris) {
            val other = when (uri.scheme) {
                "file" -> uri.path?.let { KeyfileIo.readFileBytes(File(it)) }
                else -> KeyfileIo.readLimited(this, uri)
            }
            if (other != null && KeyfileIo.sameKeyfileBytes(bytes, other)) return true
        }
        return false
    }

    private fun keyfileAddStatus(failed: String?, skipped: List<String>, nested: Boolean): String {
        if (failed != null) {
            return if (nested) {
                "Could not read $failed as a nested keyfile."
            } else {
                "Could not read $failed. Pick it again, or open it from the Files app with VC Port. Any file can be a keyfile; VeraCrypt uses the first 1 MiB."
            }
        }
        if (skipped.isNotEmpty()) {
            return "Already in this session: ${skipped.joinToString()}. Remove it first, or change the name to generate another. VeraCrypt mixes every listed keyfile — the same file twice is a different mix."
        }
        return if (nested) {
            "Nested keyfile(s) added. Same rule as outer: first 1 MiB."
        } else {
            "Keyfile(s) added. Any file works; only the first 1 MiB is mixed, same as VeraCrypt on a computer."
        }
    }

    internal fun generateSessionKeyfiles(countText: String, pattern: String, nested: Boolean): List<File> {
        val n = (countText.toIntOrNull() ?: 1).coerceIn(1, 8)
        val name = ShareHelper.sanitizeKeyfileName(pattern)
        val dir = KeyfileIo.keyfileDir(this)
        val current = if (nested) hiddenKeyfileUrisState.value else keyfileUrisState.value
        val files = mutableListOf<File>()
        val skipped = mutableListOf<String>()
        for (i in 1..n) {
            val dest = File(dir, KeyfileIo.numberedName(name, i, n))
            if (sessionHasKeyfile(current, dest) || sessionHasKeyfile(files.map { Uri.fromFile(it) }, dest)) {
                skipped += dest.name
                continue
            }
            if (NativeBridge.generateKeyfile(dest.absolutePath, 128) != 0) {
                files.forEach { KeyfileIo.wipe(it) }
                return emptyList()
            }
            files += dest
        }
        if (skipped.isNotEmpty() && files.isEmpty()) {
            statusState.value =
                "Already in this session: ${skipped.joinToString()}. Remove it first, or change the name to generate another. VeraCrypt mixes every listed keyfile — the same file twice is a different mix."
            return emptyList()
        }
        val uris = files.map { Uri.fromFile(it) }
        if (nested) {
            hiddenKeyfileUrisState.value = hiddenKeyfileUrisState.value + uris
        } else {
            keyfileUrisState.value = keyfileUrisState.value + uris
        }
        return files
    }

    internal fun offerGeneratedKeyfileCopies(
        files: List<File>,
        onStatus: (String) -> Unit,
        saveOne: (String) -> Unit
    ) {
        if (files.size == 1) {
            onStatus(
                "Generated and added ${files[0].name}. Save a copy. Change the name and generate again for another. Any extension is fine."
            )
            saveOne(files[0].name)
        } else {
            onStatus(
                "Generated ${files.size} keyfiles and added them. Save copies. Any extension is fine (.jpg, .bin, .key, …)."
            )
            beginShare()
            ShareHelper.shareFiles(this, files, "Save generated keyfiles")
        }
    }

    internal fun copyUnlockKeyfiles(
        keyfileUris: List<Uri>
    ): Pair<MutableList<File>, String?> {
        val temps = mutableListOf<File>()
        for (uri in keyfileUris) {
            val copied = KeyfileIo.copyUri(this, uri)
            if (copied == null) {
                temps.forEach { KeyfileIo.wipe(it) }
                return Pair(mutableListOf(), "Could not read a keyfile. Pick it again, or open it from the Files app with VC Port. Any file can be a keyfile.")
            }
            temps.add(copied)
        }
        return Pair(temps, null)
    }

    internal fun runChangeHeader(
        path: String,
        password: String,
        pimText: String,
        useTextPassword: Boolean,
        keyfileUris: List<Uri>,
        useBackupHeader: Boolean,
        newPassword: String,
        newPimText: String,
        newKdf: String,
        keepKeyfiles: Boolean,
        onHandle: (Long) -> Unit,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit,
        successMessage: String,
        applySessionKeyfiles: Boolean = false
    ) {
        if (path.isEmpty() && containerUriState.value == null) {
            onStatus("Choose a container first.")
            return
        }
        val text = unlockPassword(password, useTextPassword)
        val unlockUris = rememberedHeaderKeyfiles().ifEmpty { keyfileUris }
        if (text.isEmpty() && unlockUris.isEmpty()) {
            onStatus("Enter the current password or keyfiles on the Volume tab.")
            return
        }
        val nextPassword = newPassword.ifEmpty { text }
        if (!keepKeyfiles && nextPassword.isEmpty()) {
            onStatus("Removing all keyfiles needs a text password, or the volume cannot be opened.")
            return
        }
        val pimUsed = unlockPimText(password, pimText)
        val nextPim = if (newPassword.isEmpty() && (newPimText.isBlank() || newPimText == "0")) {
            Pim.value(pimUsed)
        } else {
            Pim.value(newPimText)
        }
        withHeaderTarget(path, onHandle, onEntries, onStatus) { resolved, sourceUri, key ->
        beginWork("Rewriting volume header…")
        Thread {
            val temps = mutableListOf<File>()
            val sessionTemps = mutableListOf<File>()
            try {
                val (copied, err) = copyUnlockKeyfiles(unlockUris)
                if (err != null) {
                    runOnUiThread {
                        endWork()
                        onStatus(err)
                    }
                    return@Thread
                }
                temps.addAll(copied)
                val newKeys = if (!keepKeyfiles) {
                    emptyArray()
                } else if (applySessionKeyfiles) {
                    val (sessionCopied, sessionErr) = copyUnlockKeyfiles(keyfileUris)
                    if (sessionErr != null) {
                        runOnUiThread {
                            endWork()
                            onStatus(sessionErr)
                        }
                        return@Thread
                    }
                    sessionTemps.addAll(sessionCopied)
                    sessionCopied.map { it.absolutePath }.toTypedArray()
                } else {
                    copied.map { it.absolutePath }.toTypedArray()
                }
                val rc = NativeBridge.changeHeader(
                    resolved,
                    text,
                    Pim.value(pimUsed),
                    temps.map { it.absolutePath }.toTypedArray(),
                    useBackupHeader,
                    newPassword,
                    nextPim,
                    newKdf,
                    newKeys
                )
                val commit = commitHeaderToSource(rc, resolved, sourceUri)
                runOnUiThread {
                    endWork()
                    onHandle(0)
                    onEntries(emptyList())
                    dirPathState.value = ""
                    if (HeaderCommit.succeeded(commit.outcome)) {
                        headerKeyfileUrisState.value = when {
                            !keepKeyfiles -> emptyList()
                            applySessionKeyfiles -> keyfileUris
                            else -> unlockUris
                        }
                        rememberUnlock(nextPassword, nextPim.toString(), key)
                        wipeUnlockForm()
                    }
                    onStatus(headerToolStatus(rc, commit, successMessage))
                }
            } catch (_: Exception) {
                runOnUiThread {
                    endWork()
                    onStatus("Could not rewrite the volume header.")
                }
            } finally {
                temps.forEach { KeyfileIo.wipe(it) }
                sessionTemps.forEach { KeyfileIo.wipe(it) }
            }
        }.start()
        }
    }

    private class HeaderCommitResult(val outcome: HeaderCommit.Outcome, val why: HeaderCommit.Why?)

    private fun headerToolStatus(rc: Int, commit: HeaderCommitResult, successMessage: String): String =
        when (commit.outcome) {
            HeaderCommit.Outcome.SAVED, HeaderCommit.Outcome.DIRECT -> successMessage
            HeaderCommit.Outcome.NATIVE_FAILED -> headerErrorMessage(rc)
            HeaderCommit.Outcome.NOT_SAVED -> HeaderCommit.notSaved(commit.why ?: HeaderCommit.Why.FAILED)
        }

    /** The header was written to [resolved]; does the person's file need that copy saved over it? */
    private fun headerNeedsWriteBack(resolved: String, uri: Uri?): Boolean {
        if (uri == null) return false
        if (OtgBlockStore.isPath(resolved) || resolved.startsWith("/proc/self/fd/")) return false
        if (!nativePathIsInternal(resolved)) return false
        if (uri.scheme == "file") {
            val p = uri.path ?: return false
            return File(p).absolutePath != File(resolved).absolutePath
        }
        return uri.scheme == "content"
    }

    /**
     * #44: after a header rewrite of the app's copy, save that copy over the
     * person's file (SafeSave: source fingerprint check, changed chunks only,
     * headers last, read back). Worker thread. When the save fails the app
     * copy is wiped, so nothing can later open or save the new header by
     * accident; the next action reads the person's file again.
     */
    private fun commitHeaderToSource(rc: Int, resolved: String, uri: Uri?): HeaderCommitResult {
        val needs = rc == 0 && headerNeedsWriteBack(resolved, uri)
        if (!needs) return HeaderCommitResult(HeaderCommit.outcome(rc, false, false), null)
        val file = File(resolved)
        val r = saveCacheToUri(file, uri!!, containerFingerprints[resolved])
        if (r == SaveBack.SAVED) return HeaderCommitResult(HeaderCommit.Outcome.SAVED, null)
        Hardening.wipeFile(file)
        containerFingerprints.remove(resolved)
        lastSaveBack.remove(resolved)
        val why = when (r) {
            SaveBack.MISSING -> HeaderCommit.Why.MISSING
            SaveBack.CHANGED -> HeaderCommit.Why.CHANGED
            else -> HeaderCommit.Why.FAILED
        }
        return HeaderCommitResult(HeaderCommit.outcome(rc, true, false), why)
    }

    /**
     * Header tools act on the selected container. Mounted volumes are saved
     * and closed first (#44: never close without saving); if any save fails,
     * the tool stops and changes nothing. A container with an Unsaved card
     * must be saved or discarded first, so its edits are not lost under a
     * new header. Then [block] gets the readable path, its source URI and
     * the container key.
     */
    private fun withHeaderTarget(
        path: String,
        onHandle: (Long) -> Unit,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit,
        block: (resolved: String, uri: Uri?, key: String) -> Unit
    ) {
        val key = selectedContainerKey()
        if (unsavedContainersState.value.any { it.uriKey == key }) {
            onStatus("This container has unsaved changes. Save again or discard them first. The header was not changed.")
            return
        }
        val uri = containerUriState.value
        val current = pathState.value.ifEmpty { path }
        val finish = { resolved: String ->
            if (resolved.isEmpty()) {
                onStatus(
                    when {
                        current.isEmpty() && uri == null -> "Choose a container first."
                        InPlace.isPath(current) && lastContainerCopyError.isNotEmpty() ->
                            "This tool needs a full copy of the container. $lastContainerCopyError"
                        else -> "Could not read the container file. Choose it again from Files."
                    }
                )
            } else {
                if (resolved != pathState.value) pathState.value = resolved
                block(resolved, uri, key)
            }
        }
        if (mountedVolumesState.value.isEmpty()) {
            if (!InPlace.isPath(current)) {
                finish(ensureContainerPath(current, uri, copyOnly = true))
                return
            }
            beginWork("Copying container…")
            Thread {
                val resolved = try {
                    ensureContainerPath(current, uri, copyOnly = true)
                } catch (_: Exception) {
                    ""
                }
                runOnUiThread {
                    endWork()
                    finish(resolved)
                }
            }.start()
            return
        }
        persistActiveMount(dirPathState.value, entriesState.value, listTruncatedState.value)
        beginWork("Saving mounted volumes…")
        Thread {
            val outcomes = saveAllMountedSync()
            val failed = outcomes.filter { it.hadSource && !it.saved }.map { it.label }
            // A saved mount's app copy is wiped; read the picked file again
            // here, off the UI thread (it can be gigabytes).
            val resolved = if (failed.isEmpty()) ensureContainerPath(current, uri, copyOnly = true) else ""
            runOnUiThread {
                endWork()
                clearMountedVolumeState()
                onHandle(0)
                onEntries(emptyList())
                val warn = MountReport.saveFailure(failed)
                if (warn != null) {
                    onStatus("$warn The header was not changed.")
                } else {
                    finish(resolved)
                }
            }
        }.start()
    }

    internal fun backupVolumeHeader(
        volumePath: String,
        password: String,
        pimText: String,
        useTextPassword: Boolean,
        keyfileUris: List<Uri>,
        onHandle: (Long) -> Unit,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit,
        onSaved: (File) -> Unit
    ) {
        if (volumePath.isEmpty() && containerUriState.value == null) {
            onStatus("Choose a container first.")
            return
        }
        val text = unlockPassword(password, useTextPassword)
        val pimUsed = unlockPimText(password, pimText)
        withHeaderTarget(volumePath, onHandle, onEntries, onStatus) { resolved, _, _ ->
        beginWork("Backing up volume header…")
        Thread {
            val temps = mutableListOf<File>()
            try {
                val (copied, err) = copyUnlockKeyfiles(keyfileUris)
                if (err != null) {
                    runOnUiThread {
                        endWork()
                        onStatus(err)
                    }
                    return@Thread
                }
                temps.addAll(copied)
                val dest = File(cacheDir, "volume-header.bak")
                val rc = NativeBridge.backupHeaders(
                    resolved,
                    dest.absolutePath,
                    text,
                    Pim.value(pimUsed),
                    temps.map { it.absolutePath }.toTypedArray()
                )
                runOnUiThread {
                    endWork()
                    onHandle(0)
                    onEntries(emptyList())
                    if (rc != 0) {
                        onStatus(headerErrorMessage(rc))
                    } else {
                        onStatus("Header backup ready. Save the .bak file somewhere safe, not only on this phone.")
                        onSaved(dest)
                    }
                }
            } catch (_: Exception) {
                runOnUiThread {
                    endWork()
                    onStatus("Backup volume header failed.")
                }
            } finally {
                temps.forEach { KeyfileIo.wipe(it) }
            }
        }.start()
        }
    }

    private fun restoreVolumeHeader(
        volumePath: String,
        backupUri: Uri,
        password: String,
        pimText: String,
        useTextPassword: Boolean,
        keyfileUris: List<Uri>,
        onHandle: (Long) -> Unit,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        if (volumePath.isEmpty() && containerUriState.value == null) {
            onStatus("Choose a container first.")
            return
        }
        val text = unlockPassword(password, useTextPassword)
        val pimUsed = unlockPimText(password, pimText)
        withHeaderTarget(volumePath, onHandle, onEntries, onStatus) { resolved, sourceUri, _ ->
        beginWork("Restoring volume header…")
        Thread {
            val temps = mutableListOf<File>()
            try {
                val (copied, err) = copyUnlockKeyfiles(keyfileUris)
                if (err != null) {
                    runOnUiThread {
                        endWork()
                        onStatus(err)
                    }
                    return@Thread
                }
                temps.addAll(copied)
                val backup = File(cacheDir, "restore-header.bak")
                contentResolver.openInputStream(backupUri)?.use { input ->
                    backup.outputStream().use { output -> input.copyTo(output) }
                } ?: run {
                    runOnUiThread {
                        endWork()
                        onStatus("Could not read the header backup file.")
                    }
                    return@Thread
                }
                val rc = NativeBridge.restoreHeaders(
                    resolved,
                    backup.absolutePath,
                    text,
                    Pim.value(pimUsed),
                    temps.map { it.absolutePath }.toTypedArray()
                )
                backup.delete()
                val commit = commitHeaderToSource(rc, resolved, sourceUri)
                runOnUiThread {
                    endWork()
                    onHandle(0)
                    onEntries(emptyList())
                    onStatus(
                        headerToolStatus(
                            rc,
                            commit,
                            "Restored volume header. Open with the password that was current when the backup was made."
                        )
                    )
                }
            } catch (_: Exception) {
                runOnUiThread {
                    endWork()
                    onStatus("Restore volume header failed.")
                }
            } finally {
                temps.forEach { KeyfileIo.wipe(it) }
            }
        }.start()
        }
    }

    /** Files returned [uri] for Choose container. */
    internal fun onContainerPicked(uri: Uri) {
        ShareHelper.persistRead(this, uri)
        incomingState.value = null
        containerUriState.value = uri
        containerLabelState.value = ShareHelper.displayName(this, uri) ?: "container"
        copyContainerAsync(uri) { copied ->
            val label = containerLabelState.value
            pathState.value = copied
            statusState.value = when {
                copied.isEmpty() -> lastContainerCopyError.ifEmpty { SizeUnits.APP_STORAGE_UNREADABLE }
                InPlace.isPath(copied) -> InPlace.selected(label, tooBig = !readOnlyOpenState.value)
                else -> "Selected $label. Open volume to browse folders here."
            }
        }
    }

    private fun copyContainerAsync(uri: Uri, onDone: (String) -> Unit) {
        beginWork("Opening container…")
        Thread {
            val copied = try {
                bindContainer(uri)
            } catch (_: Exception) {
                ""
            }
            runOnUiThread {
                endWork()
                onDone(copied)
            }
        }.start()
    }

    private fun releasePendingPfd() {
        try {
            pendingContainerPfd?.close()
        } catch (_: Exception) {
        }
        pendingContainerPfd = null
    }

    private fun releaseInPlacePick() {
        val path = inPlacePick
        inPlacePick = ""
        if (path.isNotEmpty()) NativeBridge.inPlaceRemove(path)
    }

    /** Native path that reads [uri] where it is, or "" when its provider cannot do that. */
    private fun pickInPlace(uri: Uri): String {
        val path = try {
            contentResolver.openFileDescriptor(uri, "r")?.use { NativeBridge.inPlaceAdd(it.fd) }
        } catch (_: Exception) {
            null
        }
        inPlacePick = path.orEmpty()
        return inPlacePick
    }

    /**
     * Android kills an app that still has a file open on a drive being
     * ejected. Stop reads from containers on it at once, then close them.
     */
    internal fun onDriveEjected(root: String?) {
        val uri = containerUriState.value
        if (inPlacePick.isNotEmpty() && uri != null && InPlace.onDrive(uri.toString(), root)) {
            NativeBridge.inPlaceRevoke(inPlacePick)
            inPlacePick = ""
            if (InPlace.isPath(pathState.value)) {
                pathState.value = ""
                containerUriState.value = null
                containerLabelState.value = ""
                statusState.value = "The drive was removed. Plug it back in and choose the container again."
            }
        }
        val victims = mountedVolumesState.value.filter { InPlace.isPath(it.path) && InPlace.onDrive(it.uriKey, root) }
        if (victims.isEmpty()) return
        victims.forEach { NativeBridge.inPlaceRevoke(it.path) }
        pendingUsbLoss += victims.map { it.handle }
        pendingUsbLossReason = "was removed"
        if (!busyState.value) closeLostUsbVolumes()
        else statusState.value = "The drive was removed. Closing its volume when the current task stops…"
    }

    private fun releaseAllContainerPfds() {
        releasePendingPfd()
        liveContainerPfds.values.forEach {
            try {
                it.close()
            } catch (_: Exception) {
            }
        }
        liveContainerPfds.clear()
    }

    private fun nativePathIsInternal(nativePath: String): Boolean {
        return nativePath.startsWith("/proc/self/fd/") ||
            OtgBlockStore.isPath(nativePath) ||
            InPlace.isPath(nativePath) ||
            nativePath.startsWith(cacheDir.absolutePath) ||
            nativePath.startsWith(filesDir.absolutePath)
    }

    private fun containerPathUsable(path: String): Boolean {
        if (path.isEmpty() || path.startsWith("/proc/self/fd/")) return false
        if (OtgBlockStore.isPath(path)) return OtgBlockStore.isReady(path)
        if (InPlace.isPath(path)) return NativeBridge.inPlaceReady(path)
        val file = File(path)
        return file.isFile && file.canRead() && file.length() > 0L
    }

    /**
     * Home / Dismount closes SAF descriptors. `/proc/self/fd/N` is then a dead
     * path, and native open reports "Could not read the container file."
     * Copy into cache so Open still has a real file. Never pass a proc fd path
     * to VeraCrypt File::Open. [copyOnly] is for tools that write to the file.
     */
    private fun ensureContainerPath(path: String, uri: Uri?, copyOnly: Boolean = false): String {
        if (containerPathUsable(path) && !(copyOnly && InPlace.isPath(path))) return path
        if (uri != null) {
            val bound = bindContainer(uri, copyOnly)
            if (containerPathUsable(bound)) return bound
        }
        return ""
    }

    /** A partition was picked but never opened: give its slot and USB connection back. */
    private fun releaseUnopenedUsbSlot(path: String) {
        if (!OtgBlockStore.isPath(path)) return
        if (mountedVolumesState.value.any { it.path == path }) return
        OtgBlockStore.release(path, flush = false)
    }

    /** Panic: no USB device names, partitions or open connections left in the UI or memory. */
    private fun forgetUsbDevices() {
        pendingOtgScsi?.close()
        pendingOtgScsi = null
        pendingOtgFile = null
        pendingUsbLoss.clear()
        releaseInPlacePick()
        otgCandidatesState.value = emptyList()
        otgDevicesState.value = emptyList()
        usbPromptDevicesState.value = emptyList()
        usbPromptOpenState.value = false
        usbPreviewLabelState.value = ""
        usbListedPreviewState.value = ""
        if (OtgBlockStore.isPath(pathState.value)) {
            pathState.value = ""
            containerLabelState.value = ""
        }
    }

    /**
     * Back from the background: a stick may have been pulled out, or its USB
     * grant revoked, while no detach broadcast reached us. Close those slots.
     */
    private fun recheckUsbSlots() {
        val names = mountedVolumesState.value
            .filter { OtgBlockStore.isPath(it.path) }
            .mapNotNull { OtgBlockStore.deviceName(it.path) }
            // The emulator's simulated stick has no UsbDevice to re-check.
            .filter { it.isNotEmpty() && it != FAKE_USB_DEVICE }
            .toSet()
        for (name in names) {
            if (!OtgUsb.stillUsable(this, name)) onUsbDeviceLost(name, "is no longer available (unplugged or USB permission removed)")
        }
    }

    /**
     * A whole-disk USB stick went away. IO on its slots fails at once, then
     * every volume mounted from it is closed and its slot released. When other
     * work is running (a copy into that volume, say) the close waits for that
     * work to end, which is quick because its USB IO now fails. Nothing is
     * remounted when the stick comes back.
     */
    internal fun onUsbDeviceLost(deviceName: String, why: String) {
        pendingOtgScsi?.let {
            if (it.deviceName == deviceName) {
                it.markGone()
                it.close()
                pendingOtgScsi = null
                otgCandidatesState.value = emptyList()
            }
        }
        otgDevicesState.value = otgDevicesState.value.filter { it.deviceName != deviceName }
        usbPromptDevicesState.value = usbPromptDevicesState.value.filter { it.deviceName != deviceName }
        val paths = OtgBlockStore.markDeviceGone(deviceName)
        if (paths.isEmpty()) return
        val victims = mountedVolumesState.value.filter { it.path in paths }
        val selectedOnly = paths.filter { p -> victims.none { it.path == p } }
        if (pathState.value in selectedOnly) {
            pathState.value = ""
            containerLabelState.value = ""
        }
        Thread { selectedOnly.forEach { OtgBlockStore.release(it, flush = false) } }.start()
        if (victims.isEmpty()) {
            statusState.value = "USB disk $why. Pick it again after you plug it back in."
            return
        }
        pendingUsbLoss += victims.map { it.handle }
        pendingUsbLossReason = why
        if (!busyState.value) closeLostUsbVolumes()
        else statusState.value = "USB disk $why. Closing its volume when the current task stops…"
    }

    private fun closeLostUsbVolumes() {
        if (pendingUsbLoss.isEmpty() || busyState.value) return
        val handles = pendingUsbLoss.toSet()
        pendingUsbLoss.clear()
        val victims = mountedVolumesState.value.filter { it.handle in handles }
        if (victims.isEmpty()) return
        val why = pendingUsbLossReason
        beginWork("Closing ${victims.first().label}…")
        Thread {
            for (v in victims) {
                if (NativeBridge.isOpen(v.handle)) NativeBridge.closeVolume(v.handle)
                if (OtgBlockStore.isPath(v.path)) OtgBlockStore.release(v.path, flush = false)
            }
            runOnUiThread {
                endWork()
                for (v in victims) {
                    finishDismountAt(-1, v, MountSaveOutcome(saved = false, hadSource = !InPlace.isPath(v.path), label = v.label))
                }
                statusState.value =
                    if (victims.all { InPlace.isPath(it.path) }) InPlace.ejected(victims.map { it.label })
                    else MountReport.usbLost(victims.map { it.label }, why)
            }
        }.start()
    }

    private fun addPermittedUsbDevice(device: UsbDevice) {
        val current = otgDevicesState.value
        otgDevicesState.value = current.filter { !OtgUsb.sameDevice(it, device) } + device
    }

    private fun openUsbMassStorage(device: UsbDevice) {
        beginWork("Reading USB disk…")
        Thread {
            try {
                pendingOtgScsi?.close()
                pendingOtgScsi = null
                val scsi = OtgScsi.open(OtgUsb.manager(this), device) {
                    runOnUiThread { onUsbDeviceLost(device.deviceName, "had its card changed or taken out, or stopped answering properly") }
                }
                val cands = OtgPartitions.probe(scsi)
                runOnUiThread {
                    pendingOtgScsi = scsi
                    otgCandidatesState.value = cands
                    endWork()
                    statusState.value =
                        "Pick a partition, then type the password and Open volume. Nothing auto-mounted."
                }
            } catch (_: Exception) {
                runOnUiThread {
                    endWork()
                    statusState.value = "Could not read that USB disk. It is not auto-mounted."
                }
            }
        }.start()
    }

    private fun refreshDocumentRoots() {
        val mounted = mountedVolumesState.value
        OtgMountShare.retainTokens(mounted.map { it.handle })
        val roots = if (OtgMountShare.shareWithFiles) {
            mounted.map { vol ->
                OtgMountShare.Root(OtgMountShare.tokenFor(vol.handle), vol.handle, vol.label)
            }
        } else {
            emptyList()
        }
        OtgMountShare.publish(roots)
        OtgMountShare.notify(this)
    }

    private fun bindContainer(uri: Uri, copyOnly: Boolean = false): String {
        releasePendingPfd()
        releaseInPlacePick()
        if (uri.scheme == "file") {
            val p = uri.path
            if (!p.isNullOrEmpty() && containerPathUsable(p)) return p
        }
        if (!copyOnly && uri.scheme == "content" && (readOnlyOpenState.value || tooBigToCopy(uri))) {
            val direct = pickInPlace(uri)
            if (direct.isNotEmpty()) return direct
        }
        return copyToCache(uri)
    }

    private fun tooBigToCopy(uri: Uri): Boolean =
        SizeUnits.shortageInAppStorage(uriLength(uri), cacheDir.usableSpace) != null

    private fun openVolumeWithFactors(
        path: String,
        password: String,
        pimText: String,
        useTextPassword: Boolean,
        keyfileUris: List<Uri>,
        useBackupHeader: Boolean,
        readOnly: Boolean,
        trueCryptMode: Boolean,
        protectHidden: Boolean,
        hiddenPassword: String,
        hiddenPimText: String,
        onHandle: (Long) -> Unit,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        val picked = containerUriState.value
        if (!readOnly && picked != null && InPlace.isPath(path) && !tooBigToCopy(picked)) {
            // Chosen with Read-only ticked and unticked since: changes need the copy.
            copyContainerAsync(picked) { copied ->
                pathState.value = copied
                if (copied.isEmpty()) {
                    onStatus(lastContainerCopyError.ifEmpty { SizeUnits.APP_STORAGE_UNREADABLE })
                } else {
                    openVolumeWithFactors(
                        copied, password, pimText, useTextPassword, keyfileUris, useBackupHeader, readOnly,
                        trueCryptMode, protectHidden, hiddenPassword, hiddenPimText, onHandle, onEntries, onStatus
                    )
                }
            }
            return
        }
        val resolved = ensureContainerPath(path, picked)
        val inPlace = InPlace.isPath(resolved)
        if (resolved.isEmpty()) {
            onStatus(
                if (path.isEmpty() && containerUriState.value == null)
                    "Choose a container first."
                else
                    "Could not read the container file. Choose it again from Files."
            )
            return
        }
        if (resolved != path) pathState.value = resolved
        val already = mountedVolumesState.value
        if (already.size >= MOUNT_SLOTS) {
            onStatus("This session already has 8 volumes mounted. Dismount one first.")
            return
        }
        val key = containerUriState.value?.toString() ?: resolved
        if (already.any { it.uriKey == key || it.path == resolved }) {
            onStatus("That container is already mounted. Switch to it on the Mounted tab.")
            return
        }
        val text = if (useTextPassword) password else ""
        if (text.isEmpty() && keyfileUris.isEmpty()) {
            onStatus("Type the volume password, or add a keyfile.")
            return
        }
        beginWork("Opening volume…")
        Thread {
            val temps = mutableListOf<File>()
            var opened = 0L
            try {
                for (uri in keyfileUris) {
                    val copied = KeyfileIo.copyUri(this, uri)
                    if (copied == null) {
                        runOnUiThread {
                            endWork()
                            val name = ShareHelper.displayName(this, uri) ?: "keyfile"
                            onStatus("Could not read $name. Pick it again, or open it from the Files app with VC Port. Any file can be a keyfile.")
                        }
                        return@Thread
                    }
                    temps.add(copied)
                }
                val result = NativeBridge.openVolume(
                    resolved,
                    text,
                    if (trueCryptMode) 0 else Pim.value(pimText),
                    useBackupHeader,
                    temps.map { it.absolutePath }.toTypedArray(),
                    readOnly || inPlace,
                    protectHidden,
                    if (protectHidden) hiddenPassword else "",
                    if (protectHidden) Pim.value(hiddenPimText) else 0
                )
                if (!NativeBridge.isOpen(result)) {
                    runOnUiThread {
                        endWork()
                        onStatus(openErrorMessage(result))
                    }
                    return@Thread
                }
                opened = result
                val listed = NativeBridge.listDir(result, "/")
                val parsed = listed.mapNotNull { parseEntry(it) }
                val truncated = parsed.any { it.name == "!truncated!" }
                val files = parsed.filter { it.name != "!error!" && it.name != "!truncated!" }
                val volumeBytes = NativeBridge.volumeSize(result)
                val space = spaceLine(result)
                runOnUiThread {
                    try {
                    endWork()
                    if (parsed.size == 1 && parsed[0].name == "!error!") {
                        NativeBridge.closeVolume(result)
                        onStatus(listErrorMessage(parsed[0].size.toInt()))
                    } else {
                        pendingContainerPfd?.let { pfd ->
                            liveContainerPfds[result] = pfd
                            pendingContainerPfd = null
                        }
                        // The open volume has its own descriptor.
                        if (inPlace) releaseInPlacePick()
                        persistActiveMount(dirPathState.value, entriesState.value, listTruncatedState.value)
                        val label = containerLabelState.value.ifEmpty { File(resolved).name }
                        val uriKey = containerUriState.value?.toString() ?: resolved
                        val next = mountedVolumesState.value + MountedVolume(
                            handle = result,
                            label = label,
                            path = resolved,
                            uriKey = uriKey,
                            dirPath = "",
                            entries = files,
                            truncated = truncated,
                            readOnly = readOnly || inPlace,
                            space = space
                        )
                        mountedVolumesState.value = next
                        refreshDocumentRoots()
                        activeMountIndexState.intValue = next.lastIndex
                        headerKeyfileUrisState.value = keyfileUris
                        rememberUnlock(text, pimText, uriKey)
                        wipeUnlockForm()
                        onHandle(result)
                        onEntries(files)
                        dirPathState.value = ""
                        listTruncatedState.value = truncated
                        tabState.intValue = 2
                        armIdleTimer()
                        var msg = "Mounted in this app. Size $volumeBytes bytes. Slots are on the Mounted tab. Tap a folder to open it, or a file to select it. Copy to volume moves selected files into another mounted container."
                        if (inPlace) msg = "${InPlace.mounted(tooBig = !readOnly)} $msg"
                        else if (readOnly) msg = "Read-only. Writes are refused. $msg"
                        if (next.size > 1) msg = "${next.size} volumes mounted. $msg"
                        if (protectHidden) msg = "Hidden volume is being protected against damage. $msg"
                        if (truncated) msg += " Listing truncated at ${NativeBridge.LIST_UI_MAX} entries. Tap Load more."
                        onStatus(msg)
                    }
                    } catch (_: Exception) {
                        if (NativeBridge.isOpen(opened)) NativeBridge.closeVolume(opened)
                        mountedVolumesState.value = mountedVolumesState.value.filter { it.handle != opened }
                        endWork()
                        onStatus("Open failed. The volume was not left mounted. (code -8)")
                    }
                }
            } catch (_: Exception) {
                if (NativeBridge.isOpen(opened)) NativeBridge.closeVolume(opened)
                runOnUiThread {
                    endWork()
                    onStatus("Open failed. The volume was not left mounted. (code -8)")
                }
            } finally {
                temps.forEach { KeyfileIo.wipe(it) }
            }
        }.start()
    }

    /** [allowOwnFiles] is for device tests only; every real intent uses the default. */
    internal fun handleIncoming(intent: Intent?, allowOwnFiles: Boolean = false) {
        if (intent == null) return
        if (PanicIntents.isPanicRequest(intent)) {
            // This activity is exported. Any app could send this, so it never
            // triggers panic (issue #12). Panic comes only from the in-app
            // button or the Quick Settings tile, which reaches us in-process
            // through PanicBus. Drop the fields so a replay does nothing either.
            setIntent(Intent(this, MainActivity::class.java).setAction(Intent.ACTION_MAIN))
            return
        }
        val uris = mutableListOf<Uri>()
        when (intent.action) {
            Intent.ACTION_SEND -> {
                IntentCompat.getParcelableExtra(intent, Intent.EXTRA_STREAM, Uri::class.java)?.let { uris.add(it) }
            }
            Intent.ACTION_SEND_MULTIPLE -> {
                IntentCompat.getParcelableArrayListExtra(intent, Intent.EXTRA_STREAM, Uri::class.java)?.let { uris.addAll(it) }
            }
            Intent.ACTION_VIEW -> {
                intent.data?.let { uris.add(it) }
            }
        }
        if (uris.isEmpty()) return
        // #15: this path is exported, so the stream may be huge or never end.
        // Copy off the main thread, within a byte budget, one at a time.
        if (!incomingBusy.compareAndSet(false, true)) {
            statusState.value = "Still receiving the last shared file. Try again when it is done."
            return
        }
        statusState.value = "Receiving shared file…"
        Thread {
            var first: File? = null
            var firstUri = uris.first()
            var refused = 0
            try {
                for (uri in uris) {
                    val (file, outcome) = ShareHelper.copyIncomingBounded(this, uri, null, allowOwnFiles)
                    if (outcome == IncomingCopy.Outcome.TOO_LARGE) refused++
                    if (file != null) {
                        first = file
                        firstUri = uri
                        break
                    }
                }
            } finally {
                runOnUiThread {
                    try {
                        finishIncoming(firstUri, first, refused)
                    } finally {
                        incomingBusy.set(false)
                    }
                }
            }
        }.start()
    }

    /** One shared/received file at a time (#15). */
    internal val incomingBusy = java.util.concurrent.atomic.AtomicBoolean(false)

    private fun finishIncoming(uri: Uri, first: File?, refused: Int) {
        if (first == null) {
            statusState.value = if (refused > 0)
                "The shared file is larger than the free app storage allows. Nothing was kept."
            else
                "Could not read the shared file."
            return
        }
        incomingState.value = first
        ShareHelper.persistRead(this, uri)
        containerUriState.value = uri
        tabState.intValue = 0
        pathState.value = copyIncomingAsContainer(first)
        containerLabelState.value = first.name
        statusState.value = if (pathState.value.isEmpty())
            lastContainerCopyError.ifEmpty { SizeUnits.APP_STORAGE_UNREADABLE }
        else
            "Received ${first.name}. Any extension can be a volume. Open with the correct password, PIM, and keyfiles, or share as-is."
    }

    private fun beginShare() {
        suppressLock = true
    }

    private fun shareInFrontEncrypted(
        incoming: File?,
        containerUri: Uri?,
        path: String,
        pickEncrypted: () -> Unit,
        onStatus: (String) -> Unit
    ) {
        when {
            incoming != null -> {
                beginShare()
                onStatus("Sharing ${incoming.name} encrypted as-is.")
                ShareHelper.shareFiles(this, listOf(incoming), "Share encrypted file")
            }
            containerUri != null || path.isNotEmpty() -> shareEncryptedVolume(containerUri, path, onStatus)
            else -> {
                onStatus("Pick the encrypted file in front of you.")
                pickEncrypted()
            }
        }
    }

    private fun startInAppPreview(
        handle: Long,
        dirPath: String,
        entry: VaultEntry,
        onStatus: (String) -> Unit
    ) {
        if (!NativeBridge.isOpen(handle) || entry.isDir) {
            onStatus("Tap one file, then View in app.")
            return
        }
        val volumePath = joinDir(dirPath, entry.name)
        if (volumePath == null) {
            onStatus(EntryName.REFUSED)
            return
        }
        beginWork("Opening ${entry.name} in this app…")
        Thread {
            val (dest, rc) = InAppPreview.materializeResult(this, handle, volumePath, entry.name)
            runOnUiThread {
                endWork()
                if (dest == null) {
                    onStatus(
                        if (rc == InAppPreview.RC_TOO_LARGE) "${entry.name} is over 64 MiB, too large to preview in-app. Nothing was written."
                        else "Could not preview ${entry.name} in-app. Export failed (code $rc)."
                    )
                    return@runOnUiThread
                }
                previewNameState.value = entry.name
                previewFileState.value = dest
                onStatus("Viewing ${entry.name} in this app. Not VLC or Files.")
            }
        }.start()
    }

    private fun shareInFrontDecrypted(
        handle: Long,
        dirPath: String,
        selected: List<VaultEntry>,
        lastPlain: List<File>,
        onStatus: (String) -> Unit
    ) {
        val livePlain = lastPlain.filter { it.exists() }
        when {
            NativeBridge.isOpen(handle) && selected.isNotEmpty() -> shareVaultFiles(handle, dirPath, selected, onStatus)
            livePlain.isNotEmpty() -> {
                beginShare()
                onStatus("Sharing decrypted ${livePlain.joinToString { it.name }}.")
                ShareHelper.shareFiles(this, livePlain, "Share decrypted files")
            }
            else -> onStatus("Tap files in an open volume, then Share decrypted.")
        }
    }

    private fun shareVaultFiles(
        handle: Long,
        dirPath: String,
        files: List<VaultEntry>,
        onStatus: (String) -> Unit
    ) {
        val toShare = files.filter { !it.isDir }
        if (!NativeBridge.isOpen(handle)) {
            onStatus("Open a volume first.")
            return
        }
        if (toShare.isEmpty()) {
            onStatus("Tap a file in the volume, then Share decrypted.")
            return
        }
        if (toShare.any { !EntryName.isSafe(it.name) }) {
            onStatus(EntryName.REFUSED)
            return
        }
        beginShare()
        beginWork("Preparing ${toShare.size} decrypted file(s)…")
        Thread {
            val dests = mutableListOf<File>()
            for (entry in toShare) {
                val volumePath = joinDir(dirPath, entry.name)
                val dest = File(ShareHelper.shareDir(this), ShareHelper.safeName(entry.name))
                val rc = if (volumePath == null) EntryName.RC_REFUSED
                else NativeBridge.exportFile(handle, volumePath, dest.absolutePath)
                if (rc != 0 || !dest.exists()) {
                    Hardening.wipeFile(dest)
                    dests.forEach { Hardening.wipeFile(it) }
                    runOnUiThread {
                        endWork()
                        onStatus(extractErrorMessage(entry.name, rc))
                    }
                    return@Thread
                }
                dests.add(dest)
            }
            runOnUiThread {
                endWork()
                // #40 parity: a second share must not orphan the first share's copies.
                lastPlainFilesState.value.filter { it !in dests }.forEach { Hardening.wipeFile(it) }
                lastPlainFilesState.value = dests
                onStatus("Share decrypted ${dests.joinToString { it.name }}.")
                ShareHelper.shareFiles(
                    this,
                    dests,
                    if (dests.size == 1) "Share ${dests[0].name}" else "Share decrypted files"
                )
            }
        }.start()
    }

    private fun shareEncryptedVolume(uri: Uri?, path: String, onStatus: (String) -> Unit) {
        beginShare()
        when {
            uri != null -> {
                onStatus("Sharing encrypted file as-is.")
                ShareHelper.shareUris(this, listOf(uri), "Share encrypted file")
            }
            path.isNotEmpty() && File(path).exists() -> {
                onStatus("Sharing encrypted file as-is.")
                ShareHelper.shareFiles(this, listOf(File(path)), "Share encrypted file")
            }
            else -> onStatus("Choose an encrypted file first.")
        }
    }

    /** Free space inside the volume. Call off the main thread: the first count reads the whole FAT. */
    private fun spaceLine(handle: Long): String =
        NativeBridge.volumeSpace(handle)?.let { SizeUnits.spaceLine(it[0], it[1]) } ?: ""

    internal fun loadDir(
        handle: Long,
        path: String,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit,
        append: Boolean = false,
        quiet: Boolean = false,
        onListed: (() -> Unit)? = null
    ) {
        if (!NativeBridge.isOpen(handle)) return
        beginWork(if (append) "Loading more…" else "Reading folder…", updateStatus = !quiet)
        Thread {
            try {
                val offset = if (append) entriesState.value.size else 0
                val listed = NativeBridge.listDir(handle, if (path.isEmpty()) "/" else path, offset)
                val parsed = listed.mapNotNull { parseEntry(it) }
                val space = spaceLine(handle)
                runOnUiThread {
                    endWork()
                    mountedVolumesState.value = mountedVolumesState.value.map {
                        if (it.handle == handle) it.copy(space = space) else it
                    }
                    if (parsed.size == 1 && parsed[0].name == "!error!") {
                        onStatus(listErrorMessage(parsed[0].size.toInt()))
                        return@runOnUiThread
                    }
                    if (onListed != null && handleState.value != handle) {
                        // #78: the person switched slots while this folder was read.
                        return@runOnUiThread
                    }
                    val truncated = parsed.any { it.name == "!truncated!" }
                    val files = parsed.filter { it.name != "!truncated!" }
                    val shown = if (append) entriesState.value + files else files
                    onListed?.invoke()
                    onEntries(shown)
                    listTruncatedState.value = truncated
                    persistActiveMount(path, shown, truncated)
                    if (truncated) onStatus("Folder listing truncated at ${NativeBridge.LIST_UI_MAX} entries. Tap Load more.")
                }
            } catch (_: Exception) {
                runOnUiThread {
                    endWork()
                    onStatus("Could not list the folder.")
                }
            }
        }.start()
    }

    /** In-volume path of a listed name, or null when the name is not one safe component (#74 #35). */
    internal fun joinDir(dir: String, name: String): String? = EntryName.join(dir, name)

    internal fun parentDir(dir: String): String = EntryName.parent(dir)

    /**
     * #78: change folder only once the new listing is in. The folder path,
     * the rows and the (cleared) selection change together on the UI thread,
     * so an action never joins the new folder with a name picked in the old
     * one, and a failed listing leaves the old folder and rows in place.
     * A result for a slot that is no longer on screen is dropped.
     */
    internal fun navigateTo(handle: Long, target: String) {
        if (!NativeBridge.isOpen(handle)) return
        selectedNamesState.value = emptySet()
        hashResultState.value = ""
        loadDir(handle, target, { entriesState.value = it }, { statusState.value = it }, onListed = {
            dirPathState.value = target
            selectedNamesState.value = emptySet()
        })
    }

    private fun openErrorMessage(code: Long): String {
        val rc = code.toInt()
        return when (rc) {
            -2 -> coded(rc, "Wrong password, PIM, or keyfile mix.")
            -6 -> coded(rc, "This container uses NTFS, ext, or another filesystem VC Port does not open. FAT and exFAT are supported.")
            -7 -> coded(rc, "VeraCrypt self-test failed. This build will not open a volume.")
            -1 -> coded(rc, "Could not read the container file.")
            -3 -> coded(rc, "Not a VeraCrypt-compatible volume, or the header is damaged.")
            -4 -> coded(rc, "Missing path or password argument.")
            -5 -> coded(rc, "Not enough memory to open the volume.")
            else -> "Open failed (code $code)."
        }
    }

    internal fun listErrorMessage(code: Int): String {
        return when (code) {
            -6 -> coded(code, "This container uses NTFS, ext, or another filesystem VC Port does not open. It is not damaged. FAT and exFAT work here.")
            -4 -> coded(code, "Could not list that folder path.")
            -5 -> coded(code, "Not enough memory to list the folder.")
            -1 -> coded(code, "Could not read the folder from the volume.")
            -3 -> coded(code, "Could not list files. The folder is not a readable FAT or exFAT directory.")
            -12 -> coded(code, "Could not list this folder. It is damaged or larger than FAT/exFAT allows, so it was not read in part. Nothing was changed. Check the volume on a computer.")
            else -> "Could not list files (code $code)."
        }
    }

    internal fun extractErrorMessage(name: String, rc: Int): String {
        return when (rc) {
            -6 -> coded(rc, "Could not extract $name. NTFS/ext are unsupported; FAT and exFAT work.")
            -4 -> coded(rc, "Could not extract $name. Bad path.")
            -5 -> coded(rc, "Could not extract $name. Not enough memory.")
            -1 -> coded(rc, "Could not extract $name. Read failed.")
            -2 -> coded(rc, "Could not extract $name. Wrong password or header.")
            -3 -> coded(rc, "Could not extract $name. The file is not in this folder.")
            -11 -> coded(rc, "Stopped extracting $name because the volume closed.")
            -12 -> coded(rc, "Could not extract $name. Its folder or cluster chain on the volume is damaged. Nothing was changed.")
            else -> "Could not extract $name (code $rc)."
        }
    }

    internal fun importErrorMessage(name: String, rc: Int, handle: Long = 0L): String {
        if (NativeBridge.isOpen(handle) && NativeBridge.protectionTriggered(handle)) {
            return coded(-10, "Hidden volume protection triggered. The outer volume is now write-protected until you dismount.")
        }
        return when (rc) {
            -6 -> coded(rc, "Could not copy $name. Folders are not created this way.")
            -4 -> coded(rc, "Could not copy $name. Bad name or path.")
            -5 -> coded(rc, "Could not copy $name. Volume is full, or the file is larger than 4 GiB (FAT limit).")
            -3 -> coded(rc, "A file named $name already exists in this folder.")
            -1 -> coded(rc, "Could not copy $name into the volume.")
            -2 -> coded(rc, "Could not copy $name. Wrong password or header.")
            -11 -> coded(rc, "Stopped copying $name because the volume closed. Nothing partial was left in it.")
            -12 -> coded(rc, "Could not change $name. The folder on the volume is damaged or too large to read whole, so nothing was changed. Check the volume on a computer.")
            else -> "Could not copy $name (code $rc)."
        }
    }

    private fun tryDeleteDocument(uri: Uri): Boolean {
        return try {
            DocumentsContract.deleteDocument(contentResolver, uri)
        } catch (_: Exception) {
            false
        }
    }

    private fun importFromDevice(
        handle: Long,
        dirPath: String,
        uris: List<Uri>,
        existingNames: Set<String>,
        move: Boolean,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        if (!NativeBridge.isOpen(handle)) {
            onStatus("Open a volume first.")
            return
        }
        if (uris.isEmpty()) return
        val verb = if (move) "Moving" else "Copying"
        beginWork(
            if (uris.size == 1) "$verb from device…"
            else "$verb ${uris.size} files from device…"
        )
        val queued = uris.map { uri ->
            val display = ShareHelper.displayName(this, uri) ?: "file"
            display to uriLength(uri).coerceAtLeast(0L)
        }
        transferQueue.begin(queued)
        publishTransferQueue()
        Thread {
            val used = existingNames.toMutableSet()
            var copied = 0
            var moved = 0
            var lastError: String? = null
            // Originals a Move may delete: read in full and imported. They are
            // deleted only after the container is saved back (#71, #83).
            val deletable = mutableListOf<Uri>()
            var unverified = 0
            val destDir = if (dirPath.isEmpty()) "/" else dirPath
            for ((index, uri) in uris.withIndex()) {
                if (!transferQueue.claim(index)) {
                    publishTransferQueue()
                    break
                }
                publishTransferQueue()
                var cache: File? = null
                var failed: String? = null
                try {
                    val display = ShareHelper.displayName(this, uri) ?: "file"
                    val name = uniqueDestName(display, used)
                    val copy = copyUriForNativeImport(uri, name, "Reading $name")
                    if (copy == null) {
                        failed = "Could not read all of $display. Nothing was imported; the original is untouched."
                        lastError = failed
                    } else {
                        cache = copy.file
                        val rc = NativeBridge.importFile(handle, destDir, copy.file.absolutePath, name)
                        if (rc != 0) {
                            failed = importErrorMessage(name, rc, handle)
                            lastError = failed
                        } else {
                            copied++
                            if (move) {
                                if (copy.complete) deletable += uri else unverified++
                            }
                        }
                    }
                } catch (_: Exception) {
                    failed = "Could not copy that file into the volume."
                    lastError = failed
                } catch (_: OutOfMemoryError) {
                    failed = "Not enough memory to copy that file into the volume."
                    lastError = failed
                } finally {
                    // #62: the wipe never throws, and even if it did the queue
                    // entry still finishes so the rest of the copy goes on.
                    try {
                        cache?.let { KeyfileIo.wipe(it) }
                    } finally {
                        transferQueue.finish(index, failed)
                        publishTransferQueue()
                    }
                }
            }
            val saveWarning = if (copied > 0) autoSaveSaveWarning(setOf(handle)) else null
            if (saveWarning == null) {
                for (uri in deletable) if (tryDeleteDocument(uri)) moved++
            }
            val cancelled = transferQueue.cancelRequested && copied < uris.size && lastError == null
            runOnUiThread {
                clearTransferQueue()
                endWork()
                val base = when {
                        cancelled && copied == 0 -> "Queue cancelled."
                        cancelled -> "Copied $copied of ${uris.size} file(s). Queue cancelled."
                        lastError != null && copied == 0 -> lastError
                        move && saveWarning != null && copied > 0 ->
                            "Copied $copied file(s) into the volume. The originals were kept because the container was not saved."
                        move && unverified > 0 && moved < copied ->
                            "Copied $copied file(s) into the volume. Kept $unverified original(s) whose size Files did not report, so the copy could not be checked; remove them in Files if you meant a move."
                        move && moved < copied ->
                            "Copied $copied file(s) into the volume. Could not delete the original; remove them in Files if you meant a move."
                        move && copied == uris.size ->
                            "Moved $copied file(s) into the volume."
                        copied == uris.size ->
                            "Copied $copied file(s) from the device into this folder."
                        else ->
                            "Copied $copied of ${uris.size} file(s) into the volume. $lastError"
                    }
                onStatus(
                    if (saveWarning != null) "$base $saveWarning"
                    else base
                )
                if (copied > 0) loadDir(handle, dirPath, onEntries, onStatus, quiet = true)
            }
        }.start()
    }

    private fun exportToDevice(
        handle: Long,
        dirPath: String,
        entry: VaultEntry,
        uri: Uri,
        move: Boolean,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        if (!NativeBridge.isOpen(handle)) {
            onStatus("Open a volume first.")
            return
        }
        if (entry.isDir) {
            onStatus("Open the folder, then copy a file inside it.")
            return
        }
        val volumePath = joinDir(dirPath, entry.name)
        if (volumePath == null) {
            onStatus(EntryName.REFUSED)
            return
        }
        beginWork(if (move) "Moving ${entry.name} to device…" else "Copying ${entry.name} to device…")
        Thread {
            val dest = File(cacheDir, "to-device-${System.nanoTime()}-${ShareHelper.safeName(entry.name)}")
            try {
                val rc = NativeBridge.exportFile(handle, volumePath, dest.absolutePath)
                if (rc != 0 || !dest.exists()) {
                    runOnUiThread {
                        endWork()
                        onStatus(extractErrorMessage(entry.name, rc))
                    }
                    return@Thread
                }
                contentResolver.openOutputStream(uri)?.use { out ->
                    dest.inputStream().use { input ->
                        copyStreamProgress(input, out, dest.length(), "Saving to device")
                    }
                } ?: run {
                    runOnUiThread {
                        endWork()
                        onStatus("Could not save ${entry.name} on the device.")
                    }
                    return@Thread
                }
                var deletedInVolume = false
                if (move) {
                    val dlt = NativeBridge.deleteFile(handle, volumePath)
                    deletedInVolume = dlt == 0
                }
                val saveWarning = if (deletedInVolume) autoSaveSaveWarning(setOf(handle)) else null
                runOnUiThread {
                    endWork()
                    when {
                        move && deletedInVolume -> {
                            onStatus(withSaveWarning("Moved ${entry.name} to the device.", saveWarning))
                            loadDir(handle, dirPath, onEntries, onStatus, quiet = true)
                        }
                        move -> onStatus("Copied ${entry.name} to the device, but could not remove it from the volume.")
                        else -> onStatus("Copied ${entry.name} to the device.")
                    }
                }
            } catch (_: Exception) {
                runOnUiThread {
                    endWork()
                    onStatus("Could not copy ${entry.name} to the device.")
                }
            } finally {
                dest.delete()
            }
        }.start()
    }

    private fun createDocumentInTree(treeUri: Uri, name: String): Uri? {
        return try {
            val docId = DocumentsContract.getTreeDocumentId(treeUri)
            val parent = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
            DocumentsContract.createDocument(
                contentResolver,
                parent,
                "application/octet-stream",
                name
            )
        } catch (_: Exception) {
            null
        }
    }

    private fun exportManyToDevice(
        handle: Long,
        dirPath: String,
        files: List<VaultEntry>,
        treeUri: Uri,
        move: Boolean,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        if (!NativeBridge.isOpen(handle)) {
            onStatus("Open a volume first.")
            return
        }
        val toCopy = files.filter { !it.isDir }
        if (toCopy.isEmpty()) {
            onStatus("Tap one or more files in the volume, then Copy to device.")
            return
        }
        val verb = if (move) "Moving" else "Copying"
        beginWork("$verb ${toCopy.size} files to device…")
        transferQueue.begin(toCopy.map { it.name to it.size })
        publishTransferQueue()
        Thread {
            var copied = 0
            var moved = 0
            var lastError: String? = null
            for ((index, entry) in toCopy.withIndex()) {
                if (!transferQueue.claim(index)) {
                    publishTransferQueue()
                    break
                }
                publishTransferQueue()
                val dest = File(cacheDir, "to-device-${System.nanoTime()}-${ShareHelper.safeName(entry.name)}")
                var failed: String? = null
                try {
                    val volumePath = joinDir(dirPath, entry.name)
                    val rc = if (volumePath == null) EntryName.RC_REFUSED else NativeBridge.exportFile(handle, volumePath, dest.absolutePath)
                    if (volumePath == null) {
                        failed = EntryName.REFUSED
                        lastError = failed
                    } else if (rc != 0 || !dest.exists()) {
                        failed = extractErrorMessage(entry.name, rc)
                        lastError = failed
                    } else {
                        val outUri = createDocumentInTree(treeUri, entry.name)
                        if (outUri == null) {
                            failed = "Could not save ${entry.name} in that folder."
                            lastError = failed
                        } else {
                            val wrote = contentResolver.openOutputStream(outUri)?.use { out ->
                                dest.inputStream().use { input ->
                                    copyStreamProgress(input, out, dest.length(), "Saving ${entry.name}")
                                }
                                true
                            } ?: false
                            if (!wrote) {
                                failed = "Could not save ${entry.name} on the device."
                                lastError = failed
                            } else {
                                copied++
                                if (move && NativeBridge.deleteFile(handle, volumePath) == 0) moved++
                            }
                        }
                    }
                } catch (_: Exception) {
                    failed = "Could not copy ${entry.name} to the device."
                    lastError = failed
                } finally {
                    Hardening.wipeFile(dest)
                    transferQueue.finish(index, failed)
                    publishTransferQueue()
                }
            }
            val cancelled = transferQueue.cancelRequested && copied < toCopy.size && lastError == null
            val saveWarning = if (moved > 0) autoSaveSaveWarning(setOf(handle)) else null
            runOnUiThread {
                clearTransferQueue()
                endWork()
                onStatus(
                    withSaveWarning(when {
                        cancelled && copied == 0 -> "Queue cancelled."
                        cancelled -> "Copied $copied of ${toCopy.size} file(s). Queue cancelled."
                        lastError != null && copied == 0 -> lastError
                        move && moved < copied ->
                            "Copied $copied file(s) to the device, but could not remove ${copied - moved} from the volume."
                        move && copied == toCopy.size ->
                            "Moved $copied file(s) to the device."
                        copied == toCopy.size ->
                            "Copied $copied file(s) to the device."
                        else ->
                            "Copied $copied of ${toCopy.size} file(s) to the device. $lastError"
                    }, saveWarning)
                )
                if (move && moved > 0) loadDir(handle, dirPath, onEntries, onStatus, quiet = true)
            }
        }.start()
    }

    private fun formatFatStamp(date: Int, time: Int): String {
        if (date == 0) return "unknown"
        val year = 1980 + (date shr 9)
        val month = (date shr 5) and 0xF
        val day = date and 0x1F
        val hour = time shr 11
        val min = (time shr 5) and 0x3F
        return "%04d-%02d-%02d %02d:%02d UTC".format(year, month, day, hour, min)
    }

    private fun formatEntryProperties(entry: VaultEntry): String {
        val kind = if (entry.isDir) "Folder" else "File"
        val size = if (entry.isDir) "" else ", ${formatSize(entry.size)}"
        return "$kind ${entry.name}$size, modified ${formatFatStamp(entry.dosDate, entry.dosTime)}. Browsed in this app; this is not a mounted drive."
    }

    internal fun hashVaultFiles(
        handle: Long,
        dirPath: String,
        files: List<VaultEntry>,
        onStatus: (String) -> Unit
    ) {
        if (!NativeBridge.isOpen(handle) || files.isEmpty()) {
            onStatus("Tap a file, then SHA-256 in volume.")
            return
        }
        hashResultState.value = ""
        beginWork("Hashing ${files.size} file(s) inside the volume…")
        Thread {
            val lines = mutableListOf<String>()
            try {
                files.forEachIndexed { index, entry ->
                    val pct = (index * 100) / files.size
                    NativeBridge.setProgress(pct, "Hashing ${index + 1} of ${files.size}: ${entry.name}")
                    // #35: fixed folder, random name; the listed name never becomes a host path.
                    val dest = File(cacheDir, "hash-${java.util.UUID.randomUUID()}")
                    val volumePath = joinDir(dirPath, entry.name)
                    val rc = if (volumePath == null) EntryName.RC_REFUSED
                    else NativeBridge.exportFile(handle, volumePath, dest.absolutePath)
                    if (rc != 0 || !dest.isFile) {
                        lines.add(if (volumePath == null) "${entry.name}: refused (unsafe name)" else "${entry.name}: hash failed")
                        Hardening.wipeFile(dest)
                        NativeBridge.setProgress(
                            ((index + 1) * 100) / files.size,
                            "Hash failed: ${entry.name}"
                        )
                        return@forEachIndexed
                    }
                    val hex = dest.inputStream().use { stream ->
                        val md = java.security.MessageDigest.getInstance("SHA-256")
                        val buf = ByteArray(64 * 1024)
                        var hashed = 0L
                        val total = dest.length().coerceAtLeast(1L)
                        while (true) {
                            val n = stream.read(buf)
                            if (n <= 0) break
                            md.update(buf, 0, n)
                            hashed += n
                            val filePct = ((index * 100) + ((hashed * 100) / total).toInt()) / files.size
                            NativeBridge.setProgress(
                                filePct.coerceIn(0, 99),
                                "Hashing ${index + 1} of ${files.size}: ${entry.name}"
                            )
                        }
                        md.digest().joinToString("") { b -> "%02x".format(b) }
                    }
                    Hardening.wipeFile(dest)
                    lines.add("${entry.name}: $hex")
                    NativeBridge.setProgress(
                        ((index + 1) * 100) / files.size,
                        "Hashed ${entry.name}"
                    )
                }
                runOnUiThread {
                    val summary = "SHA-256 in volume (temp wiped): " + lines.joinToString(" · ")
                    hashResultState.value = summary
                    endWork()
                    onStatus(summary)
                }
            } catch (_: Exception) {
                runOnUiThread {
                    endWork()
                    onStatus("SHA-256 in volume failed.")
                }
            }
        }.start()
    }

    private fun mkdirInVolume(
        handle: Long,
        dirPath: String,
        name: String,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        if (!NativeBridge.isOpen(handle)) {
            onStatus("Open a volume first.")
            return
        }
        beginWork("Creating folder $name…")
        Thread {
            val rc = NativeBridge.mkdir(handle, if (dirPath.isEmpty()) "/" else dirPath, name)
            val saveWarning = if (rc == 0) autoSaveSaveWarning(setOf(handle)) else null
            runOnUiThread {
                endWork()
                if (rc != 0) onStatus(importErrorMessage(name, rc, handle))
                else {
                    val base = "Created folder $name."
                    onStatus(if (saveWarning != null) "$base $saveWarning" else base)
                    loadDir(handle, dirPath, onEntries, onStatus, quiet = true)
                }
            }
        }.start()
    }

    internal fun renameVaultEntry(
        handle: Long,
        dirPath: String,
        entry: VaultEntry,
        newName: String,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        val volumePath = joinDir(dirPath, entry.name)
        if (volumePath == null) {
            onStatus(EntryName.REFUSED)
            return
        }
        beginWork("Renaming ${entry.name}…")
        Thread {
            val rc = NativeBridge.renameFile(handle, volumePath, newName)
            // #55: save the change to the picked file now, like mkdir does.
            val saveWarning = if (rc == 0) autoSaveSaveWarning(setOf(handle)) else null
            runOnUiThread {
                endWork()
                if (rc != 0) onStatus(importErrorMessage(entry.name, rc, handle))
                else {
                    onStatus(withSaveWarning("Renamed ${entry.name} to $newName.", saveWarning))
                    loadDir(handle, dirPath, onEntries, onStatus, quiet = true)
                }
            }
        }.start()
    }

    internal fun deleteVaultEntry(
        handle: Long,
        dirPath: String,
        entry: VaultEntry,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        val path = joinDir(dirPath, entry.name)
        if (path == null) {
            onStatus(EntryName.REFUSED)
            return
        }
        beginWork(if (entry.isDir) "Deleting folder ${entry.name}…" else "Deleting ${entry.name}…")
        Thread {
            val rc = if (entry.isDir) NativeBridge.rmdir(handle, path) else NativeBridge.deleteFile(handle, path)
            val saveWarning = if (rc == 0) autoSaveSaveWarning(setOf(handle)) else null
            runOnUiThread {
                endWork()
                if (rc != 0) {
                    onStatus(
                        if (entry.isDir && rc == -3) "Folder $path is not empty."
                        else importErrorMessage(entry.name, rc, handle)
                    )
                } else {
                    onStatus(withSaveWarning("Deleted ${entry.name}.", saveWarning))
                    loadDir(handle, dirPath, onEntries, onStatus, quiet = true)
                }
            }
        }.start()
    }

    internal fun wipeFreeSpace(
        handle: Long,
        dirPath: String,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        if (!NativeBridge.isOpen(handle)) {
            onStatus("Open a volume first.")
            return
        }
        beginWork("Wiping free space…")
        Thread {
            val rc = NativeBridge.wipeFreeSpace(handle)
            val saveWarning = if (rc == 0) autoSaveSaveWarning(setOf(handle)) else null
            runOnUiThread {
                endWork()
                if (rc != 0) {
                    onStatus(
                        if (NativeBridge.protectionTriggered(handle))
                            "Hidden volume protection triggered. The outer volume is now write-protected until you dismount. (code -10)"
                        else
                            "Could not wipe free space (code $rc). Read-only volumes refuse this."
                    )
                } else {
                    onStatus(
                        withSaveWarning(
                            "Wiped unused FAT clusters. Deleted file contents in free space are overwritten.",
                            saveWarning
                        )
                    )
                    loadDir(handle, dirPath, onEntries, onStatus, quiet = true)
                }
            }
        }.start()
    }

    internal fun restoreEmbeddedHeader(
        volumePath: String,
        password: String,
        pimText: String,
        useTextPassword: Boolean,
        keyfileUris: List<Uri>,
        onHandle: (Long) -> Unit,
        onEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        if (volumePath.isEmpty() && containerUriState.value == null) {
            onStatus("Choose a container first.")
            return
        }
        val text = unlockPassword(password, useTextPassword)
        val pimUsed = unlockPimText(password, pimText)
        withHeaderTarget(volumePath, onHandle, onEntries, onStatus) { resolved, sourceUri, _ ->
        beginWork("Restoring from the embedded backup header…")
        Thread {
            val temps = mutableListOf<File>()
            try {
                val (copied, err) = copyUnlockKeyfiles(keyfileUris)
                if (err != null) {
                    runOnUiThread {
                        endWork()
                        onStatus(err)
                    }
                    return@Thread
                }
                temps.addAll(copied)
                val rc = NativeBridge.restoreHeaders(
                    resolved,
                    "",
                    text,
                    Pim.value(pimUsed),
                    temps.map { it.absolutePath }.toTypedArray()
                )
                val commit = commitHeaderToSource(rc, resolved, sourceUri)
                runOnUiThread {
                    endWork()
                    onHandle(0)
                    onEntries(emptyList())
                    onStatus(
                        headerToolStatus(
                            rc,
                            commit,
                            "Restored from embedded backup header. Open with the same password, PIM, and keyfiles."
                        )
                    )
                }
            } catch (_: Exception) {
                runOnUiThread {
                    endWork()
                    onStatus("Restore from embedded backup header failed.")
                }
            } finally {
                temps.forEach { KeyfileIo.wipe(it) }
            }
        }.start()
        }
    }

    private fun parseEntry(line: String): VaultEntry? {
        val parts = EntryName.splitListing(line) ?: return null
        val isDir = parts.getOrNull(1) == "1"
        val size = parts.getOrNull(2)?.toLongOrNull() ?: 0L
        val dosDate = parts.getOrNull(3)?.toIntOrNull() ?: 0
        val dosTime = parts.getOrNull(4)?.toIntOrNull() ?: 0
        return VaultEntry(parts[0], isDir, size, dosDate, dosTime)
    }

    private fun copyIncomingAsContainer(file: File): String {
        lastContainerCopyError = ""
        val name = ShareHelper.sanitizeDisguiseName(file.name)
        if (file.absolutePath.startsWith(cacheDir.absolutePath) ||
            file.absolutePath.startsWith(filesDir.absolutePath)
        ) {
            return file.absolutePath
        }
        val outFile = KeyfileIo.uniqueNamed(File(cacheDir, "containers").apply { mkdirs() }, name)
        SizeUnits.shortageInAppStorage(file.length(), cacheDir.usableSpace)?.let {
            lastContainerCopyError = it
            return ""
        }
        file.copyTo(outFile, overwrite = false)
        if (!outFile.exists() || outFile.length() == 0L) {
            outFile.delete()
            lastContainerCopyError = SizeUnits.APP_STORAGE_UNREADABLE
            return ""
        }
        return outFile.absolutePath
    }

    internal fun transferBetweenVolumes(
        srcHandle: Long,
        srcDir: String,
        files: List<VaultEntry>,
        dest: MountedVolume,
        move: Boolean,
        onSrcEntries: (List<VaultEntry>) -> Unit,
        onStatus: (String) -> Unit
    ) {
        if (!NativeBridge.isOpen(srcHandle) || !NativeBridge.isOpen(dest.handle)) {
            onStatus("Open both volumes first.")
            return
        }
        val toCopy = files.filter { !it.isDir }
        if (toCopy.isEmpty()) {
            onStatus("Tap one or more files, then Copy to volume or Move to volume.")
            return
        }
        if (srcHandle == dest.handle) {
            onStatus("Pick a different volume.")
            return
        }
        val label = dest.label
        val verb = if (move) "Moving" else "Copying"
        beginWork(
            if (toCopy.size == 1) "$verb ${toCopy[0].name} to $label…"
            else "$verb ${toCopy.size} files to $label…"
        )
        transferQueue.begin(toCopy.map { it.name to it.size })
        publishTransferQueue()
        Thread {
            var copied = 0
            var moved = 0
            var lastError: String? = null
            for ((index, entry) in toCopy.withIndex()) {
                if (!transferQueue.claim(index)) {
                    publishTransferQueue()
                    break
                }
                publishTransferQueue()
                val temp = File(cacheDir, "xfer-${System.nanoTime()}-${ShareHelper.safeName(entry.name)}")
                var failed: String? = null
                try {
                    val srcPath = joinDir(srcDir, entry.name)
                    val rcExport = if (srcPath == null) EntryName.RC_REFUSED else NativeBridge.exportFile(srcHandle, srcPath, temp.absolutePath)
                    if (srcPath == null) {
                        failed = EntryName.REFUSED
                        lastError = failed
                    } else if (rcExport != 0 || !temp.exists()) {
                        failed = extractErrorMessage(entry.name, rcExport)
                        lastError = failed
                    } else {
                        val destDir = dest.dirPath.ifEmpty { "/" }
                        val rcImport = NativeBridge.importFile(dest.handle, destDir, temp.absolutePath, entry.name)
                        if (rcImport != 0) {
                            failed = importErrorMessage(entry.name, rcImport, dest.handle)
                            lastError = failed
                        } else {
                            copied++
                            if (move) {
                                if (NativeBridge.deleteFile(srcHandle, srcPath) == 0) moved++
                            }
                        }
                    }
                } catch (_: Exception) {
                    failed = "Could not copy ${entry.name} into the other volume."
                    lastError = failed
                } finally {
                    Hardening.wipeFile(temp)
                    transferQueue.finish(index, failed)
                    publishTransferQueue()
                }
            }
            val saveHandles = mutableSetOf<Long>()
            if (copied > 0) saveHandles.add(dest.handle)
            if (move && moved > 0) saveHandles.add(srcHandle)
            val saveWarning = if (saveHandles.isNotEmpty()) autoSaveSaveWarning(saveHandles) else null
            val cancelled = transferQueue.cancelRequested && copied < toCopy.size && lastError == null
            runOnUiThread {
                clearTransferQueue()
                endWork()
                val base = when {
                        cancelled && copied == 0 -> "Queue cancelled."
                        cancelled -> "Copied $copied of ${toCopy.size} file(s). Queue cancelled."
                        lastError != null && copied == 0 -> lastError
                        move && moved < copied ->
                            "Copied $copied file(s) into $label. Could not delete ${copied - moved} from the source volume."
                        move && copied == toCopy.size ->
                            "Moved $copied file(s) into $label."
                        copied == toCopy.size ->
                            "Copied $copied file(s) into $label."
                        else ->
                            "Copied $copied of ${toCopy.size} file(s) into $label. $lastError"
                    }
                onStatus(
                    if (saveWarning != null) "$base $saveWarning"
                    else base
                )
                loadDir(srcHandle, srcDir, { listed ->
                    onSrcEntries(listed)
                    persistActiveMount(srcDir, listed, listTruncatedState.value)
                }, onStatus, quiet = true)
                refreshMountedListing(dest.handle, dest.dirPath)
            }
        }.start()
    }

    private fun refreshMountedListing(handle: Long, dirPath: String) {
        if (!NativeBridge.isOpen(handle)) return
        Thread {
            try {
                val listed = NativeBridge.listDir(handle, if (dirPath.isEmpty()) "/" else dirPath)
                val parsed = listed.mapNotNull { parseEntry(it) }
                val truncated = parsed.any { it.name == "!truncated!" }
                val files = parsed.filter { it.name != "!error!" && it.name != "!truncated!" }
                val space = spaceLine(handle)
                runOnUiThread {
                    val list = mountedVolumesState.value.toMutableList()
                    val i = list.indexOfFirst { it.handle == handle }
                    if (i >= 0) {
                        list[i] = list[i].copy(entries = files, truncated = truncated, space = space)
                        mountedVolumesState.value = list
                    }
                }
            } catch (_: Exception) {
            }
        }.start()
    }

    /**
     * Save [src] over the document at [uri] without ever truncating it first.
     * See [SafeSave]: atomic rename for file paths, and an in-place sync that
     * rewrites only changed chunks (headers last) for SAF documents. Only a
     * provider that refuses "rw" or gives a non-seekable pipe (usually a cloud
     * provider that stages the upload itself) falls back to a full stream write.
     */
    /** Remember a closed volume's unsaved cache copy for Save again / Save as copy. Any thread. */
    private fun keepUnsaved(vol: MountedVolume) {
        val reason = when (lastSaveBack[vol.path]) {
            SaveBack.MISSING -> "The drive or file is not reachable (unplugged?)."
            SaveBack.CHANGED -> "The file was changed elsewhere since you opened it, so it was not overwritten."
            else -> "Writing to it failed."
        }
        val entry = UnsavedContainer(vol.label, vol.path, vol.uriKey, reason)
        runOnUiThread {
            unsavedContainersState.value =
                unsavedContainersState.value.filter { it.cachePath != vol.path } + entry
        }
    }

    private fun retryUnsaved(entry: UnsavedContainer) {
        val uri = Uri.parse(entry.uriKey)
        beginWork("Saving ${entry.label}…")
        Thread {
            val file = File(entry.cachePath)
            val r = if (file.isFile) saveCacheToUri(file, uri, containerFingerprints[entry.cachePath]) else SaveBack.FAILED
            runOnUiThread {
                endWork()
                if (r == SaveBack.SAVED) {
                    forgetUnsaved(entry)
                    statusState.value = "Saved ${entry.label}."
                } else {
                    lastSaveBack[entry.cachePath] = r
                    val again = entry.copy(
                        reason = when (r) {
                            SaveBack.MISSING -> "Still not reachable. Plug the drive back in, then Save again."
                            SaveBack.CHANGED -> "The file was changed elsewhere. Use Save as copy to keep your changes."
                            else -> "Writing failed again."
                        }
                    )
                    unsavedContainersState.value = unsavedContainersState.value.map {
                        if (it.cachePath == entry.cachePath) again else it
                    }
                    statusState.value = "Not saved: ${entry.label}. ${again.reason}"
                }
            }
        }.start()
    }

    private fun saveUnsavedAsCopy(entry: UnsavedContainer, uri: Uri) {
        beginWork("Saving a copy of ${entry.label}…")
        Thread {
            val file = File(entry.cachePath)
            val ok = file.isFile && saveCacheToUri(file, uri, null) == SaveBack.SAVED
            runOnUiThread {
                endWork()
                if (ok) {
                    forgetUnsaved(entry)
                    statusState.value = "Saved a copy of ${entry.label}. The original was not touched."
                } else {
                    statusState.value = "Could not save a copy of ${entry.label}."
                }
            }
        }.start()
    }

    private fun forgetUnsaved(entry: UnsavedContainer) {
        Hardening.wipeFile(File(entry.cachePath))
        containerFingerprints.remove(entry.cachePath)
        lastSaveBack.remove(entry.cachePath)
        unsavedContainersState.value = unsavedContainersState.value.filter { it.cachePath != entry.cachePath }
    }

    private fun copyFileToUri(src: File, uri: Uri): Boolean = saveCacheToUri(src, uri, null) == SaveBack.SAVED

    /**
     * #80: save a generated keyfile or a header backup to [uri]. "Saved" only
     * when every byte is on the destination and read back (same path as the
     * Create save); a stream that never opens is a failure, not a success.
     */
    internal fun saveToolFile(file: File, uri: Uri): String {
        val ok = try {
            file.isFile && file.length() > 0L && copyFileToUri(file, uri)
        } catch (_: Exception) {
            false
        }
        return if (ok) "Saved ${file.name}."
        else "Could not save ${file.name}. The file the picker made may be empty; delete it and try again."
    }

    /**
     * Save [src] over the document at [uri]. With [expected], the source must
     * still match what was copied in (see [SafeSave.Fingerprint]); a drive
     * that is gone is MISSING, a source changed elsewhere is CHANGED, and in
     * both cases nothing is written.
     */
    private fun saveCacheToUri(src: File, uri: Uri, expected: SafeSave.Fingerprint?): SaveBack {
        if (!src.isFile || src.length() <= 0L) return SaveBack.FAILED
        if (uri.scheme == "content" && expected != null) {
            val reachable = try {
                contentResolver.openFileDescriptor(uri, "r")?.use { true } ?: false
            } catch (_: Exception) {
                false
            }
            if (!reachable) return SaveBack.MISSING
        }
        return saveCacheToUriInner(src, uri, expected)
    }

    private fun saveCacheToUriInner(src: File, uri: Uri, expected: SafeSave.Fingerprint?): SaveBack {
        if (uri.scheme == "file") {
            val target = uri.path?.let { File(it) } ?: return SaveBack.FAILED
            if (SafeSave.replaceFileAtomically(src, target)) return SaveBack.SAVED
            // No room or no permission for a sibling: fall back to the
            // non-truncating chunk sync. The target is still untouched here.
            return try {
                SafeSave.syncFileInPlace(src, target)
                SaveBack.SAVED
            } catch (_: Exception) {
                SaveBack.FAILED
            }
        }
        val inPlace = try {
            contentResolver.openFileDescriptor(uri, "rw")?.use { pfd ->
                java.io.RandomAccessFile(src, "r").use { s ->
                    java.io.FileInputStream(pfd.fileDescriptor).use { dIn ->
                        FileOutputStream(pfd.fileDescriptor).use { dOut ->
                            val res = SafeSave.syncInPlace(s.channel, dIn.channel, dOut.channel, {
                                pfd.fileDescriptor.sync()
                            }, expected)
                            // Next save of this cache is checked against what was just written.
                            if (expected != null) res.fingerprint?.let { containerFingerprints[src.absolutePath] = it }
                        }
                    }
                }
                SaveBack.SAVED
            }
        } catch (_: SafeSave.SourceChangedException) {
            SaveBack.CHANGED
        } catch (_: java.io.FileNotFoundException) {
            // Provider refused mode "rw" before anything was written.
            null
        } catch (e: java.io.IOException) {
            // ESPIPE (pipe-backed provider) fails on the first read, before any write.
            if (e.message?.contains("ESPIPE") == true || e.message?.contains("seek", true) == true) null
            else SaveBack.FAILED
        } catch (_: UnsupportedOperationException) {
            null
        } catch (_: IllegalArgumentException) {
            null
        } catch (_: Exception) {
            SaveBack.FAILED
        }
        if (inPlace != null) return inPlace
        return if (streamCopyToUri(src, uri)) SaveBack.SAVED else SaveBack.FAILED
    }

    /** Last resort for providers without seekable "rw": full write with truncate. */
    private fun streamCopyToUri(src: File, uri: Uri): Boolean {
        val expected = src.length()
        for (mode in listOf("wt", "w")) {
            try {
                val ok = contentResolver.openOutputStream(uri, mode)?.use { out ->
                    val copied = src.inputStream().use { it.copyTo(out) }
                    out.flush()
                    if (out is FileOutputStream) out.fd.sync()
                    copied == expected
                } ?: continue
                return ok
            } catch (_: IllegalArgumentException) {
                continue
            } catch (_: java.io.FileNotFoundException) {
                continue
            } catch (_: Exception) {
                return false
            }
        }
        return false
    }

    internal fun copyToCache(uri: Uri): String {
        lastContainerCopyError = ""
        val display = ShareHelper.displayName(this, uri) ?: "volume.hc"
        val name = ShareHelper.sanitizeDisguiseName(display)
        val len = uriLength(uri)
        SizeUnits.shortageInAppStorage(len, cacheDir.usableSpace)?.let {
            lastContainerCopyError = it
            return ""
        }
        val input = KeyfileIo.openReadable(this, uri)
        if (input == null) {
            lastContainerCopyError = SizeUnits.APP_STORAGE_UNREADABLE
            return ""
        }
        val outFile = KeyfileIo.uniqueNamed(File(cacheDir, "containers").apply { mkdirs() }, name)
        try {
            outFile.outputStream().use { output ->
                copyStreamProgress(input, output, len, "Copying container")
            }
        } finally {
            input.close()
        }
        if (!outFile.exists() || outFile.length() == 0L) {
            outFile.delete()
            lastContainerCopyError = SizeUnits.APP_STORAGE_UNREADABLE
            return ""
        }
        if (len > 0 && outFile.length() != len) {
            outFile.delete()
            lastContainerCopyError = SizeUnits.APP_STORAGE_UNREADABLE
            return ""
        }
        if (uri.scheme == "content") {
            // Snapshot of the source as copied, so a later save can tell if the
            // file on the drive was changed or replaced meanwhile.
            try {
                containerFingerprints[outFile.absolutePath] = SafeSave.fingerprint(outFile) { pct ->
                    NativeBridge.setProgress(pct, "Checking container")
                }
            } catch (_: Exception) {
            }
        }
        return outFile.absolutePath
    }
}
