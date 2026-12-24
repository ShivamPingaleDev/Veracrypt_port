package dev.shivampingale.vcport

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class InPlaceTest {
    private val stick = "content://com.android.externalstorage.documents/document/1A2B-3C4D%3Abox%2Fbig%3A1.hc"

    @Test
    fun ejectClosesOnlyTheDriveThatWent() {
        assertTrue(InPlace.onDrive(stick, "/storage/1A2B-3C4D"))
        assertTrue(InPlace.onDrive(stick, "/storage/1a2b-3c4d/"))
        assertTrue(InPlace.onDrive(stick, "/mnt/media_rw/1A2B-3C4D"))
        assertFalse(InPlace.onDrive(stick, "/storage/FFFF-0000"))
    }

    @Test
    fun phoneStorageStaysOpen() {
        val own = "content://com.android.externalstorage.documents/document/primary%3ADownload%2Fbig.hc"
        assertFalse(InPlace.onDrive(own, "/storage/1A2B-3C4D"))
        assertFalse(InPlace.onDrive("content://com.android.providers.downloads.documents/document/12", "/storage/1A2B-3C4D"))
    }

    @Test
    fun unknownPlaceCountsAsOnTheDrive() {
        assertTrue(InPlace.onDrive("content://com.example.files/document/7", "/storage/1A2B-3C4D"))
        assertTrue(InPlace.onDrive(stick, null))
        assertTrue(InPlace.onDrive("content://com.android.externalstorage.documents/document/%zz", "/storage/1A2B-3C4D"))
    }

    @Test
    fun onlyOwnPathsAreInPlace() {
        assertTrue(InPlace.isPath("/vcport-inplace/3"))
        assertFalse(InPlace.isPath("/data/user/0/app/cache/containers/vcport-inplace/3"))
        assertFalse(InPlace.isPath(""))
    }
}
