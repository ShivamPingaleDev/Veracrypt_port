package dev.shivampingale.vcport

/** KiB, MiB, and GiB for Create size fields. 1024-based. */
enum class SizeUnit(val label: String, val factor: Long) {
    KiB("KiB", 1024L),
    MiB("MiB", 1024L * 1024L),
    GiB("GiB", 1024L * 1024L * 1024L);

    companion object {
        val labels: List<String> = entries.map { it.label }
        fun fromLabel(label: String): SizeUnit = entries.find { it.label == label } ?: MiB
    }
}

object SizeUnits {
    const val MIN_VOLUME = 2L * 1024L * 1024L
    const val MAX_VOLUME = 64L * 1024L * 1024L * 1024L
    const val FAT_MAX_FILE = 0xFFFFFFFFL
    /** Extra room besides the payload when copying a container into app cache. */
    const val APP_STORAGE_HEADROOM = 32L shl 20

    const val APP_STORAGE_UNREADABLE =
        "Could not copy the container into app storage. Pick it again from Files."

    fun appStorageNeed(payload: Long): Long = payload + APP_STORAGE_HEADROOM

    fun notEnoughAppStorage(payload: Long, free: Long): String {
        val need = appStorageNeed(payload)
        return "Not enough free space in app storage. Needs ${formatBytes(need)}; this phone has ${formatBytes(free)}."
    }

    fun shortageInAppStorage(payload: Long, free: Long): String? {
        if (payload <= 0L) return null
        if (free < appStorageNeed(payload)) return notEnoughAppStorage(payload, free)
        return null
    }

    fun toBytes(amount: Long, unit: SizeUnit): Long {
        if (amount <= 0L) return 0L
        val factor = unit.factor
        if (amount > Long.MAX_VALUE / factor) return Long.MAX_VALUE
        return amount * factor
    }

    fun formatBytes(bytes: Long): String {
        if (bytes >= 1024L * 1024L * 1024L) {
            val g = bytes.toDouble() / (1024.0 * 1024.0 * 1024.0)
            return "${"%.2f".format(g)} GiB"
        }
        if (bytes >= 1024L * 1024L) {
            val m = (bytes + (1L shl 20) - 1) / (1L shl 20)
            return "$m MiB"
        }
        val k = (bytes + 1023) / 1024
        return "$k KiB"
    }

    /** "1.99 GiB free of 2.00 GiB". Free space is rounded down, so it never promises room that is not there. */
    fun spaceLine(free: Long, total: Long): String = "${roundedDown(free)} free of ${roundedDown(total)}"

    private fun roundedDown(bytes: Long): String = when {
        bytes >= SizeUnit.GiB.factor -> {
            val part = (bytes % SizeUnit.GiB.factor) * 100 / SizeUnit.GiB.factor
            "${bytes / SizeUnit.GiB.factor}.${part.toString().padStart(2, '0')} GiB"
        }
        bytes >= SizeUnit.MiB.factor -> "${bytes / SizeUnit.MiB.factor} MiB"
        else -> "${bytes / SizeUnit.KiB.factor} KiB"
    }

    /** Whole number + unit for the Create size field. Rounds up to fit. */
    fun fit(bytes: Long): Pair<Long, SizeUnit> {
        val n = bytes.coerceIn(MIN_VOLUME, MAX_VOLUME)
        val gib = SizeUnit.GiB.factor
        val mib = SizeUnit.MiB.factor
        if (n >= gib && n % gib == 0L) {
            return (n / gib) to SizeUnit.GiB
        }
        if (n >= mib) {
            val m = (n + mib - 1) / mib
            if (m >= 1024L && m % 1024L == 0L) {
                return (m / 1024L) to SizeUnit.GiB
            }
            return m to SizeUnit.MiB
        }
        return ((n + 1023) / 1024) to SizeUnit.KiB
    }
}
