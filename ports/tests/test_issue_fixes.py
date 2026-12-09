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


if __name__ == "__main__":
    unittest.main()
