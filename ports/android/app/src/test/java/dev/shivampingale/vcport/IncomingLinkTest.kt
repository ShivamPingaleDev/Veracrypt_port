package dev.shivampingale.vcport

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** Links from other apps must never make us open our own private files. */
class IncomingLinkTest {
    private val pkg = "dev.shivampingale.vcport"
    private fun ok(scheme: String?, authority: String?) = ShareHelper.isForeignContent(pkg, scheme, authority)

    @Test
    fun acceptsOtherAppsContent() {
        assertTrue(ok("content", "com.android.providers.media.documents"))
        assertTrue(ok("content", "0@media"))
        assertTrue(ok("content", "dev.shivampingale.vcportable.files"))
    }

    @Test
    fun refusesFilesAndOwnProviders() {
        assertFalse(ok("file", null))
        assertFalse(ok("FILE", ""))
        assertFalse(ok(null, null))
        assertFalse(ok("content", null))
        assertFalse(ok("content", "$pkg.share"))
        assertFalse(ok("content", "$pkg.documents"))
        assertFalse(ok("content", "0@$pkg.share"))
        assertFalse(ok("content", "DEV.shivampingale.vcport.share"))
        assertFalse(ok("android.resource", pkg))
    }
}
