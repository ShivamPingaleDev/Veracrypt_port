package dev.shivampingale.vcport

/**
 * JNI to libvcport. Loading the library runs startRuntime, which only probes
 * AES and SHA. Workers start later, on open, create, header tools, and
 * benchmark. importFile takes a cache path. flushVolume runs while the
 * handle is still open and does not write the container back by itself.
 */
object NativeBridge {
    const val LIST_UI_MAX = 1024
    init {
        System.loadLibrary("vcport")
        startRuntime()
    }
    private external fun startRuntime()

    external fun openVolume(
        path: String,
        password: String,
        pim: Int,
        backup: Boolean,
        keyfiles: Array<String>,
        readOnly: Boolean,
        protectHidden: Boolean = false,
        hiddenPassword: String = "",
        hiddenPim: Int = 0
    ): Long
    /**
     * Safe from any thread while a copy runs on another: the copy stops at the
     * next cluster and returns -11, then the volume is flushed and freed. A
     * second close, or any call with the old handle afterwards, is harmless.
     */
    /** See [InPlace]. Copies [fd], so the caller closes its own. Null when the file cannot be read where it is. */
    external fun inPlaceAdd(fd: Int): String?
    external fun inPlaceReady(path: String): Boolean
    external fun inPlaceRemove(path: String)
    /** The drive is going: reads by a volume opened from [path] now fail. */
    external fun inPlaceRevoke(path: String)
    external fun closeVolume(handle: Long)
    /** Panic: close every open volume at once. Returns how many were open. */
    external fun closeAllVolumes(): Int
    external fun flushVolume(handle: Long)
    /** Clear a stalled USB endpoint in both the drive and the phone. 0 or a negative errno. */
    external fun usbClearHalt(fd: Int, endpoint: Int): Int
    external fun volumeSize(handle: Long): Long
    external fun listRoot(handle: Long): Array<String>
    external fun listDir(handle: Long, path: String, offset: Int): Array<String>
    fun listDir(handle: Long, path: String): Array<String> = listDir(handle, path, 0)
    external fun exportFile(handle: Long, name: String, destPath: String): Int
    /** As [exportFile], but returns -13 (too large) before creating [destPath] when the file is over [maxBytes] (#29). */
    external fun exportFileMax(handle: Long, name: String, destPath: String, maxBytes: Long): Int
    external fun importFile(handle: Long, destDir: String, srcPath: String, destName: String): Int
    external fun deleteFile(handle: Long, path: String): Int
    external fun mkdir(handle: Long, parentDir: String, name: String): Int
    external fun rmdir(handle: Long, path: String): Int
    external fun renameFile(handle: Long, path: String, newName: String): Int
    external fun wipeFreeSpace(handle: Long): Int
    external fun wrapFile(srcPath: String, destPath: String, password: String, originalName: String): Int
    external fun unwrapFile(srcPath: String, destDir: String, password: String): String?
    external fun isWrap(path: String): Boolean
    external fun generatePassword(length: Int): String?
    external fun createVolume(
        path: String,
        password: String,
        pim: Int,
        sizeBytes: Long,
        cipher: String,
        kdf: String,
        keyfiles: Array<String>,
        hiddenPassword: String,
        hiddenPim: Int,
        hiddenSizeBytes: Long,
        hiddenKeyfiles: Array<String>,
        filesystem: String,
        fullFormat: Boolean = false
    ): Int
    external fun addEntropy(samples: ByteArray)
    external fun entropyPercent(): Int
    external fun resetEntropy()
    external fun changeHeader(
        path: String,
        password: String,
        pim: Int,
        keyfiles: Array<String>,
        backup: Boolean,
        newPassword: String,
        newPim: Int,
        newKdf: String,
        newKeyfiles: Array<String>
    ): Int
    external fun backupHeaders(
        volumePath: String,
        backupPath: String,
        password: String,
        pim: Int,
        keyfiles: Array<String>
    ): Int
    external fun restoreHeaders(
        volumePath: String,
        backupPath: String,
        password: String,
        pim: Int,
        keyfiles: Array<String>
    ): Int
    external fun generateKeyfile(path: String, size: Int): Int
    external fun volumeInfo(handle: Long): String?
    /** [free, total] bytes of the filesystem inside the volume, or null when it cannot be counted. */
    external fun volumeSpace(handle: Long): LongArray?
    external fun protectionTriggered(handle: Long): Boolean
    external fun benchmark(): String?
    external fun testVectors(): Int
    /** Official CRC-32, Argon2id, and EncryptionTest::TestAll. */
    external fun autoTest(): Int
    /**
     * Hardware memory tagging as the kernel applied it to this process:
     * [platformProbe, hwSupported, mode, topByteIgnore, stackTaggingBuild].
     * mode: -1 unknown, 0 off, 1 sync, 2 async, 3 asymmetric.
     */
    external fun memtagStatus(): IntArray?
    external fun memtagStatusText(): String
    external fun resetProgress()
    external fun setProgress(percent: Int, phase: String)
    external fun progressPercent(): Int
    external fun progressPhase(): String

    /**
     * True for a volume handle, false for an openVolume error code (0, -1..-12).
     * Handles are opaque native tokens, not addresses: always odd and at least
     * 1024 away from zero. Same check as jni_live_handle in android_jni.cpp.
     */
    fun isOpen(handle: Long): Boolean = (handle <= -1024L || handle >= 1024L) && (handle and 1L) != 0L

    val CIPHERS = listOf(
        "AES",
        "Serpent",
        "Twofish",
        "Camellia",
        "Kuznyechik",
        "AES(Twofish)",
        "AES(Twofish(Serpent))",
        "Camellia(Kuznyechik)",
        "Camellia(Serpent)",
        "Kuznyechik(AES)",
        "Kuznyechik(Serpent(Camellia))",
        "Kuznyechik(Twofish)",
        "Serpent(AES)",
        "Serpent(Twofish(AES))",
        "Twofish(Serpent)"
    )
    val KDFS = listOf(
        "HMAC-SHA-512",
        "HMAC-SHA-256",
        "HMAC-BLAKE2s-256",
        "HMAC-Whirlpool",
        "HMAC-Streebog",
        "Argon2"
    )
    const val DEFAULT_CIPHER = "AES(Twofish(Serpent))"
    const val DEFAULT_KDF = "HMAC-SHA-512"
}
