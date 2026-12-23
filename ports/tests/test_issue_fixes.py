#!/usr/bin/env python3
"""Source contracts for #13 (handle table), #16 (no test hooks in release),
#40 (iOS leave wipes share copies) and #62 (chunked wipe always deletes).

The behaviour itself is tested natively (test_close_race_main.cpp), in the
Android JVM tests (PlainWipeTest) and by check-release-test-hooks.sh on the
built APK/IPA. These checks keep the pieces from drifting apart.
"""

from __future__ import annotations

import re
import subprocess
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from repo_paths import read, resolve  # noqa: E402

KT = "ports/android/app/src/main/java/dev/shivampingale/vcport/"
HOOKS = "ports/android/app/src/androidTest/java/dev/shivampingale/vcport/MainActivityTestHooks.kt"


class HandleTableTests(unittest.TestCase):
    def test_native_hands_out_tokens_not_addresses(self) -> None:
        src = read("ports/shared/vc_mobile.cpp")
        self.assertIn("std::unordered_map <uintptr_t, VcVolume *> gVols", src)
        self.assertNotIn("std::unordered_set <VcVolume *> gVols", src)
        self.assertIn("next_token_unlocked", src)
        self.assertIn("return reinterpret_cast <VcVolume *> (token);", src)
        # Lookup and lease in one critical section.
        guard = src.split("class VolumeUse", 1)[1].split("#define VC_ENTER", 1)[0]
        lookup = guard.index("lookup_unlocked (v)")
        lease = guard.index("real->inflight++")
        unlock = guard.index("io_ = std::unique_lock")
        self.assertLess(lookup, lease)
        self.assertLess(lease, unlock)
        # VC_ENTER rebinds to the real pointer.
        self.assertIn("(vol) = vcUse_.real ()", src)

    def test_jni_and_kotlin_shape_checks_agree(self) -> None:
        jni = read("ports/shared/android_jni.cpp")
        kt = read(KT + "NativeBridge.kt")
        self.assertIn("(handle <= -1024 || handle >= 1024) && (handle & 1) != 0", jni)
        self.assertIn("(handle <= -1024L || handle >= 1024L) && (handle and 1L) != 0L", kt)

    def test_leave_during_work_is_queued_not_skipped(self) -> None:
        main = read(KT + "MainActivity.kt")
        onstop = main.split("override fun onStop()", 1)[1].split("private fun leaveNow()", 1)[0]
        self.assertIn("leaveDeferred = true", onstop)
        end = main.split("internal fun endWork()", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("runDeferredLeave()", end)
        ios = read("ports/ios/VCPort/ContentView.swift")
        self.assertIn("deferLeaveUntilWorkEnds()", ios)
        ios_end = ios.split("func endWork() {", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("runDeferredLeave()", ios_end)
        self.assertIn("cancelDeferredLeave()", ios)


class ReleaseHookTests(unittest.TestCase):
    def test_android_main_has_no_testing_methods(self) -> None:
        for path in resolve(KT).glob("*.kt"):
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(re.search(r"\btesting[A-Z]\w*", text), path.name)
            self.assertNotIn("@androidx.annotation.VisibleForTesting", text, path.name)
        self.assertIn("field = value && BuildConfig.DEBUG", read(KT + "MainActivity.kt"))
        self.assertIn("fake != null && BuildConfig.DEBUG", read(KT + "MainActivity.kt"))

    def test_check_script_lists_every_android_hook(self) -> None:
        hooks = set(re.findall(r"MainActivity\.(testing[A-Za-z]+)", read(HOOKS)))
        self.assertGreater(len(hooks), 20)
        script = read("ports/scripts/check-release-test-hooks.sh")
        listed = set(re.search(r"APK_PATTERNS='([^']*)'", script).group(1).split("|"))
        self.assertEqual(hooks - listed, set(), "add new hooks to check-release-test-hooks.sh")

    def test_ios_test_controls_are_debug_only(self) -> None:
        testing = read("ports/ios/VCPort/VcPortTesting.swift")
        cls = testing.index("final class VcPortTesting")
        self.assertLess(testing.index("#if DEBUG"), cls)
        self.assertTrue(testing.rstrip().endswith("#endif"))
        view = read("ports/ios/VCPort/ContentView.swift")
        install = view.index("func installTestingHooks()")
        self.assertIn("#if DEBUG", view[install - 200:install])
        for path in resolve("ports/ios/VCPort").glob("*.swift"):
            if path.name == "VcPortTesting.swift":
                continue
            text = path.read_text(encoding="utf-8")
            for m in re.finditer(r"VcPortTesting", text):
                before = text[: m.start()]
                self.assertGreater(before.count("#if DEBUG"), before.count("#endif"), f"{path.name}: VcPortTesting outside #if DEBUG")
        yml = read("ports/ios/project.yml")
        self.assertIn("Release:\n      ENABLE_TESTABILITY: NO", yml)
        self.assertNotIn("    ENABLE_TESTABILITY: YES\nconfigFiles", yml)

    def test_ci_runs_the_check(self) -> None:
        ci = read(".github/workflows/vcport.yml")
        self.assertIn('check-release-test-hooks.sh --apk "$apk"', ci)
        self.assertIn('check-release-test-hooks.sh --ipa "$ipa"', ci)

    def test_check_script_self_test(self) -> None:
        r = subprocess.run(["sh", str(resolve("ports/scripts/check-release-test-hooks.sh")), "--self-test"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


class PlaintextLeftoverTests(unittest.TestCase):
    def test_ios_never_drops_share_list_without_wiping(self) -> None:
        view = read("ports/ios/VCPort/ContentView.swift")
        lines = view.splitlines()
        for i, line in enumerate(lines):
            if line.strip() == "lastPlain = []":
                window = "\n".join(lines[max(0, i - 3):i])
                self.assertTrue("lastPlain.forEach" in window, f"line {i + 1}: lastPlain cleared without wipe")
        leave = view.split("func dismountOnLeave()", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("lastPlain.forEach { wipeFile($0) }", leave)

    def test_wipes_are_chunked_and_always_delete(self) -> None:
        wipe = read(KT + "PlainWipe.kt")
        self.assertIn("ByteArray(CHUNK)", wipe)
        self.assertIn("finally", wipe)
        unlock = read(KT + "UnlockFactors.kt")
        self.assertNotIn("ByteArray(len)", unlock)
        self.assertIn("PlainWipe.wipe(file)", unlock)
        self.assertIn("PlainWipe.wipe(file, OVERWRITE_CAP)", read(KT + "Hardening.kt"))
        swift = read("ports/ios/VCPort/PanicShred.swift")
        self.assertIn("enum PlainWipe", swift)
        self.assertNotIn("Data(count: length)", read("ports/ios/VCPort/ContentView.swift"))
        self.assertNotIn("Data(count: length)", read("ports/ios/VCPort/InAppPreview.swift"))

    def test_import_copy_wipe_cannot_skip_queue_finish(self) -> None:
        main = read(KT + "MainActivity.kt")
        imp = main.split("private fun importFromDevice(", 1)[1]
        self.assertIn("} finally {\n                        transferQueue.finish(index, failed)", imp)
        copy = main.split("private fun copyUriForNativeImport(", 1)[1].split("internal fun createContainer", 1)[0]
        self.assertIn("if (result == null) KeyfileIo.wipe(outFile)", copy)


class FsWriteOrderContracts(unittest.TestCase):
    """#22 #50 #51 #70 #84: FAT/exFAT silent corruption. Behaviour is tested
    in vc_fs_faults_test (every write, crash point, flush and read of each
    operation, an independent checker and fsck) and FsWriteOrderTest(s) on
    both phones. These checks keep the pieces from drifting apart."""

    def test_damaged_code_is_shared_and_shown_on_both_phones(self) -> None:
        h = read("ports/shared/vc_mobile.h")
        self.assertIn("VC_ERR_DAMAGED = -12", h)
        kt = read(KT + "MainActivity.kt")
        ios = read("ports/ios/VCPort/ContentView.swift")
        self.assertEqual(kt.count("-12 -> coded("), 3)
        self.assertEqual(ios.count("case -12: return coded("), 3)

    def test_directories_are_read_whole_or_refused(self) -> None:
        src = read("ports/shared/vc_mobile.cpp")
        # No prefix reads: the old 8 MiB stop and 32768-entry parse cap.
        self.assertNotIn("8 * 1024 * 1024", src)
        self.assertNotIn("cap > 32768", src)
        self.assertIn("VC_FAT_READ_FAILED", src)
        ex = read("ports/shared/vc_exfat.cpp")
        self.assertNotIn("hops++ < 4096", ex)
        self.assertNotIn("save_root_prefix", ex)

    def test_directory_writes_go_through_the_ordered_store(self) -> None:
        src = read("ports/shared/vc_mobile.cpp")
        ex = read("ports/shared/vc_exfat.cpp")
        self.assertNotIn("fat_store_dir", src)
        self.assertIn("fat_dir_commit (", src)
        self.assertIn("ex_commit (", ex)
        self.assertNotIn("write_chain (", ex)
        for text in (src, ex):
            self.assertIn('#include "vc_dir_store.h"', text)

    def test_fault_test_runs_everywhere(self) -> None:
        cm = read("ports/shared/CMakeLists.txt")
        self.assertIn("add_executable(vc_fs_faults_test test_fs_faults_main.cpp)", cm)
        san = read("ports/shared/run_native_sanitized.sh")
        self.assertIn("vc_fs_faults_test", san)
        suite = read("ports/android/app/src/androidTest/java/dev/shivampingale/vcport/UiWalkSuite.kt")
        self.assertIn("FsWriteOrderTest::class", suite)
        walk = read("ports/scripts/run-ui-walk.sh")
        self.assertIn("VCPortTests/FsWriteOrderTests", walk)


class MediumBundleSixTests(unittest.TestCase):
    """B6 (#15 #38 #43 #48). Behaviour: IncomingCopyTest (JVM),
    vc_hostile_meta_test (#38), vc_volume_test (#43). These keep the app
    wiring from drifting."""

    def test_incoming_share_is_bounded_and_off_the_main_thread(self) -> None:
        share = read(KT + "ShareHelper.kt")
        self.assertIn("IncomingCopy.budget(inbox.usableSpace)", share)
        self.assertIn('File(inbox, "in-" + java.util.UUID.randomUUID()', share)
        self.assertNotIn("input.copyTo(output)", share)
        main = read(KT + "MainActivity.kt")
        handle = main.split("internal fun handleIncoming(", 1)[1].split("private fun finishIncoming", 1)[0]
        self.assertIn("Thread {", handle)
        self.assertIn("copyIncomingBounded", handle)

    def test_nested_volume_always_full_format(self) -> None:
        native = read("ports/shared/vc_mobile.cpp")
        self.assertIn("options->full_format != 0 || hiddenSize > 0", native)
        self.assertIn("fullFormat = createFullFormat || createHidden", read(KT + "CreateVolumeForm.kt"))
        self.assertIn("let fullFormat = createFullFormat || createHidden", read("ports/ios/VCPort/ContentView.swift"))
        self.assertIn("if (same_secret (*password, *hiddenPassword))", native)

    def test_biometric_factors_follow_enrollment_and_wipe(self) -> None:
        vault = read(KT + "BiometricVault.kt")
        self.assertIn("spec.setInvalidatedByBiometricEnrollment(true)", vault)
        self.assertNotIn("setInvalidatedByBiometricEnrollment(false)", vault)
        self.assertNotIn("AUTH_DEVICE_CREDENTIAL", vault)
        self.assertIn('KEY_ALIAS = "vc_port_volume_key_v3"', vault)
        self.assertIn('"vc_port_volume_key_v3"', read(KT + "Hardening.kt"))
        self.assertIn("Hardening.forgetDeviceUnlock(", read(KT + "ToolsPane.kt"))
        store = read("ports/ios/VCPort/BiometricStore.swift")
        self.assertIn(".biometryCurrentSet", store)
        self.assertNotIn(".userPresence,", store)
        tools = read("ports/ios/VCPort/ContentView+Tools.swift")
        wipe = tools.split('Button("Wipe cached passwords")', 1)[1].split("}", 1)[0]
        self.assertIn("BiometricStore.deleteAll()", wipe)
        self.assertIn("BiometricStore.deleteAll()", read("ports/ios/VCPort/ContentView.swift"))

if __name__ == "__main__":
    unittest.main()


class HeaderAndSaveTruthTests(unittest.TestCase):
    """Medium bundle 1: #41 #44 #55 #64 #80. Behaviour is tested natively
    (test_header_commit_main.cpp), in HeaderCommitTest (JVM), and in the
    Android/iOS walks (HeaderSaveTruthTest). These keep the pieces wired."""

    def test_native_builds_both_headers_before_writing(self) -> None:
        src = read("ports/shared/vc_mobile.cpp")
        reenc = src[src.index("static int ReEncryptOpened"):src.index("int vc_change_header")]
        self.assertNotIn("ReEncryptHeader", reenc)
        self.assertLess(reenc.index("EncryptHeaderCopy (header, password, pim, kdf, backup)"), reenc.index("CommitHeaders"))
        restore = src[src.index("int vc_restore_headers"):src.index("int vc_generate_keyfile")]
        self.assertIn("CommitHeaders (volume", restore)
        self.assertNotIn("volume.Write (newHeader)", restore)
        commit = src[src.index("static int CommitHeaders"):src.index("static int EncryptHeaderCopy")]
        self.assertLess(commit.index("WriteHeaderSlot (file, backupOffset, backup)"),
                        commit.index("WriteHeaderSlot (file, primaryOffset, primary)"),
                        "backup slot first, primary is the commit point")
        self.assertIn("HeaderSlotMatches", commit)

    def test_fault_hooks_never_reach_phone_builds(self) -> None:
        src = read("ports/shared/vc_mobile.cpp")
        hook = src.index("void vc_testing_set_header_fault")
        guard = src.rindex("#ifdef VC_TEST_FAULTS", 0, hook)
        self.assertNotIn("#endif", src[guard:hook])
        self.assertNotIn("#else", src[guard:hook])
        cmake = read("ports/shared/CMakeLists.txt")
        define = cmake.index("VC_TEST_FAULTS=1")
        branch = cmake.rindex("elseif(NOT CMAKE_SYSTEM_NAME STREQUAL \"iOS\")", 0, define)
        self.assertGreater(branch, cmake.index("if(ANDROID)\n\tadd_library(vcport SHARED"))
        self.assertIn("vc_header_commit_test", read("ports/shared/run_native_sanitized.sh"))

    def test_header_tools_report_success_only_after_save(self) -> None:
        kt = read(KT + "MainActivity.kt")
        body = kt[kt.index("internal fun runChangeHeader("):kt.index("private class HeaderCommitResult")]
        self.assertNotIn("closeMountedVolume()", body)
        self.assertIn("withHeaderTarget(", body)
        self.assertLess(body.index("commitHeaderToSource(rc"), body.index("rememberUnlock("))
        self.assertIn("HeaderCommit.succeeded(commit.outcome)", body)
        for fn in ("internal fun backupVolumeHeader(", "private fun restoreVolumeHeader(", "internal fun restoreEmbeddedHeader("):
            seg = kt[kt.index(fn):kt.index("}.start()", kt.index(fn))]
            self.assertNotIn("closeMountedVolume()", seg, fn)
            self.assertIn("withHeaderTarget(", seg, fn)
        swift = read("ports/ios/VCPort/ContentView.swift")
        ios = swift[swift.index("func runChangeHeader("):swift.index("func headerToolStatus(")]
        self.assertNotIn("closeVolume()", ios)
        self.assertLess(ios.index("commitHeaderToPicked(rc"), ios.index("rememberUnlock("))
        self.assertNotIn("saveHeaderChangeToPicked", swift)

    def test_remembered_secret_is_bound_to_its_container(self) -> None:
        kt = read(KT + "MainActivity.kt")
        self.assertIn("rememberUnlock(text, pimText, uriKey)", kt)
        self.assertIn("if (rememberedSecretApplies()) lastUnlockPassword else", kt)
        swift = read("ports/ios/VCPort/ContentView.swift")
        self.assertIn("rememberedSecretApplies ? lastUnlockPassword", swift)
        self.assertIn("key: HeaderCommit.key(picked?.source ?? sourceURL)", swift)

    def test_every_volume_change_autosaves(self) -> None:
        kt = read(KT + "MainActivity.kt")
        for fn in ("internal fun renameVaultEntry(", "internal fun deleteVaultEntry(", "internal fun wipeFreeSpace(",
                   "private fun exportToDevice(", "private fun exportManyToDevice("):
            start = kt.index(fn)
            seg = kt[start:kt.index("}.start()", start)]
            self.assertIn("autoSaveSaveWarning(setOf(handle))", seg, fn)
        swift = read("ports/ios/VCPort/ContentView.swift")
        for fn in ("func renameSelected(", "func deleteSelected(", "func wipeFreeSpace(", "func exportToDevice("):
            start = swift.index(fn)
            seg = swift[start:swift.index("\n    func ", start + 10)]
            self.assertTrue("autoSaveThenReport(" in seg or "autoSaveSaveWarning(" in seg, fn)

    def test_tool_saver_checks_the_write(self) -> None:
        kt = read(KT + "MainActivity.kt")
        saver = kt[kt.index("val toolSaver ="):kt.index("val restoreHeaderPicker")]
        self.assertNotIn("openOutputStream", saver)
        self.assertIn("saveToolFile(file, uri)", saver)
        fn = kt[kt.index("internal fun saveToolFile("):]
        fn = fn[:fn.index("\n    }\n")]
        self.assertIn("copyFileToUri(file, uri)", fn)


class WrongEntryContracts(unittest.TestCase):
    """#78 #74 #35 #82: actions reach the entry shown. Behaviour is tested in
    vc_fs_integrity_test (crafted names, two-dot names), EntryNameTest /
    WrongEntryTests (pure rules) and the WrongEntry walks on both phones."""

    def test_exfat_refuses_only_dot_components(self) -> None:
        src = read("ports/shared/vc_exfat.cpp")
        self.assertNotIn('strstr (path, "..")', src)
        self.assertIn("int path_bad (const char *path)", src)

    def test_listed_names_only_join_through_entry_name(self) -> None:
        kt = read(KT + "MainActivity.kt")
        self.assertIn("internal fun joinDir(dir: String, name: String): String? = EntryName.join(dir, name)", kt)
        self.assertNotIn('"hash-${entry.name}"', kt)
        ios = read("ports/ios/VCPort/ContentView.swift")
        self.assertIn("func joinDir(_ dir: String, _ name: String) -> String? {", ios)
        self.assertNotIn('"hash-\\(entry.name)"', ios)
        # No listed name becomes a host path in the temp folder (#35).
        self.assertIsNone(re.search(r"temporaryDirectory\s*\.appendingPathComponent\(entry\.name", ios))
        provider = read(KT + "VolumeDocumentsProvider.kt")
        self.assertIn("if (!EntryName.isSafe(e.first)) continue", provider)

    def test_both_entry_name_rules_agree(self) -> None:
        kt = read(KT + "EntryName.kt")
        swift = read("ports/ios/VCPort/EntryName.swift")
        for text in (kt, swift):
            self.assertIn('name == "." || name == ".."', text)
        self.assertIn("it == '/' || it == '\\\\' || it < ' ' || it == '\\u007f'", kt)
        self.assertIn('$0 == "/" || $0 == "\\\\" || $0.value < 0x20 || $0.value == 0x7F', swift)

    def test_folder_changes_go_through_navigate(self) -> None:
        kt = read(KT + "MainActivity.kt")
        self.assertNotIn("dirPath = parentDir(dirPath)", kt)
        self.assertNotIn("dirPath = joinDir(", kt)
        nav = kt.split("internal fun navigateTo(", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("onListed = {", nav)
        mounted = read("ports/ios/VCPort/ContentView+Mounted.swift")
        self.assertNotIn("dirPath = parentDir(dirPath)", mounted)
        self.assertNotIn("dirPath = joinDir(", mounted)
        ios = read("ports/ios/VCPort/ContentView.swift")
        nav = ios.split("func navigate(to target: String) {", 1)[1].split("\n    }\n", 1)[0]
        self.assertLess(nav.index(".failure"), nav.index("dirPath = target"))


class PageSizeContracts(unittest.TestCase):
    """Android warns on every launch when a library is linked for 4 KB pages."""

    def test_android_library_links_for_16k_pages(self) -> None:
        cm = read("ports/shared/CMakeLists.txt")
        self.assertRegex(cm, r"target_link_options\(vcport PRIVATE [^)]*-Wl,-z,max-page-size=16384")
