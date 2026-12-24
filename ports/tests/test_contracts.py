#!/usr/bin/env python3
"""Device-version and high-threat contract tests.

Run without Android SDK or Xcode. These assert that every VC Port
surface (Android FOSS, Android GitHub, iOS, shared native)
stays on the same version pin and keeps the FOSS / high-threat defaults.
"""

from __future__ import annotations

import json
import re
import subprocess
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from repo_paths import ROOT, PORTS, FULL_TREE, read, resolve, read_android_ui, read_ios_ui  # noqa: E402


def load_version() -> dict:
    return json.loads(read("ports/version.json"))


def gradle_field(name: str) -> str:
    text = read("ports/android/app/build.gradle")
    m = re.search(rf"{name}\s+['\"]?([^'\"\s]+)['\"]?", text)
    if not m:
        raise AssertionError(f"missing {name} in build.gradle")
    return m.group(1)


class VersionMatrixTests(unittest.TestCase):
    """Every device build must advertise the same VC Port version."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.v = load_version()
        cls.port = cls.v["port_version"]
        cls.upstream = cls.v["upstream_version"]
        cls.commit = cls.v["upstream_commit"]
        cls.code = str(cls.v["android_version_code"])
        cls.repo = cls.v["source_repo"]
        cls.manifest = cls.v["update_manifest"]

    def test_version_json_shape(self) -> None:
        for key in (
            "port_version",
            "android_version_code",
            "upstream_name",
            "upstream_git",
            "upstream_releases",
            "upstream_tag",
            "upstream_version",
            "upstream_commit",
            "source_repo",
            "update_manifest",
            "notes",
            "download_url",
            "android_url",
            "android_apk_sha256",
            "source_sha256",
        ):
            self.assertIn(key, self.v)
        self.assertEqual(self.v["upstream_name"], "VeraCrypt")
        self.assertEqual(self.v["upstream_git"], "https://github.com/veracrypt/VeraCrypt.git")
        self.assertEqual(
            self.v["upstream_releases"],
            "https://api.github.com/repos/veracrypt/VeraCrypt/releases/latest",
        )
        self.assertTrue(str(self.v["upstream_tag"]).startswith("VeraCrypt_"))
        self.assertRegex(self.port, r"^\d+\.\d+\.\d+$")
        self.assertEqual(len(self.commit), 40)
        self.assertEqual(int(self.v["android_version_code"]), int(self.code))
        self.assertTrue(self.repo.startswith("https://"))
        self.assertTrue(self.manifest.startswith("https://"))
        self.assertIn("Veracrypt_port", self.repo)
        self.assertIn("ports/version.json", self.manifest)

    def test_port_version_h(self) -> None:
        plist = read("ports/ios/VCPort/Info.plist")
        pin = read("ports/android/app/src/main/java/dev/shivampingale/vcport/SourcePin.kt")
        self.assertIn(self.port, plist)
        self.assertIn(self.commit, plist)
        self.assertIn("https://github.com/veracrypt/VeraCrypt.git", plist)
        self.assertIn("ShivamPingaleDev/Veracrypt_port", plist)
        self.assertIn("ports/version.json", plist)
        self.assertIn("BuildConfig.PORT_VERSION", pin)
        if FULL_TREE:
            self.assertFalse(resolve("src/Main/PortVersion.h").exists())

    def test_upstream_commit_file(self) -> None:
        pin = read("ports/UPSTREAM_COMMIT").strip()
        self.assertEqual(pin, self.commit)

    def test_android_gradle(self) -> None:
        self.assertEqual(gradle_field("applicationId"), "dev.shivampingale.vcport")
        self.assertEqual(gradle_field("minSdk"), "28")
        self.assertEqual(gradle_field("targetSdk"), "35")
        gradle = read("ports/android/app/build.gradle")
        self.assertIn("versionJson.port_version", gradle)
        self.assertIn("android_version_code", gradle)
        self.assertIn("SOURCE_MANIFEST", gradle)
        self.assertIn("version.json", gradle)
        self.assertIn("armeabi-v7a", gradle)
        self.assertIn("arm64-v8a", gradle)
        self.assertIn("'x86'", gradle)
        self.assertIn("x86_64", gradle)
        self.assertIn("ENABLE_UPDATE_CHECK", gradle)
        self.assertNotIn("ENABLE_SKINS", gradle)
        self.assertNotIn("applicationIdSuffix", gradle)
        self.assertIn("UPSTREAM_GIT", gradle)
        self.assertIn("UPSTREAM_RELEASES", gradle)
        self.assertIn("minifyEnabled false", gradle)
        self.assertIn("c++_static", gradle)
        release = gradle.split("buildTypes {", 1)[1].split("debug {", 1)[0]
        self.assertIn("abiFilters 'armeabi-v7a', 'arm64-v8a'", release)
        self.assertIn("debuggable false", release)
        self.assertIn("debugSymbolLevel 'NONE'", release)
        self.assertNotIn("x86_64", release)
        default = gradle.split("defaultConfig {", 1)[1].split("flavorDimensions", 1)[0]
        self.assertNotIn("x86", default)
        debug = gradle.split("debug {", 1)[1].split("buildFeatures", 1)[0]
        self.assertIn("'x86'", debug)
        self.assertIn("x86_64", debug)
        self.assertIn("-Wl,--gc-sections", read("ports/shared/CMakeLists.txt"))
        pool = read("ports/overlay/src/Volume/EncryptionThreadPool.cpp")
        self.assertIn("TC_ANDROID", pool)
        self.assertIn("cpuCount > 2", pool)
        self.assertIn("RunningThreads.clear()", pool)
        self.assertIn("__atomic_load_n", pool)  # StopPending polled while phones Stop() the pool
        self.assertIn("threads.swap (RunningThreads)", pool)
        self.assertIn("abortOnError true", gradle)
        self.assertIn("VC_PORT_RELEASE_STORE_FILE", gradle)
        self.assertNotIn("play-services", gradle)
        self.assertNotIn("firebase", gradle.lower())

    def test_android_update_checkers(self) -> None:
        pin = read("ports/android/app/src/main/java/dev/shivampingale/vcport/SourcePin.kt")
        checker = read("ports/android/app/src/main/java/dev/shivampingale/vcport/UpdateChecker.kt")
        main = read_android_ui()
        self.assertIn("BuildConfig.PORT_VERSION", pin)
        self.assertIn("BuildConfig.SOURCE_MANIFEST", pin)
        self.assertIn("never downloads or installs", pin)
        self.assertIn("SourcePin.localVersion", checker)
        self.assertIn('error("This build has no network")', checker)
        self.assertNotIn("HttpURLConnection", checker)
        self.assertNotIn("TrustedNet", checker)
        self.assertNotIn("Check for updates", main)
        self.assertIn("does not install itself", main)
        self.assertIn("SourcePin.describeBuild", main)
        self.assertIn("sync-upstream.sh", read("ports/UPSTREAM.md"))
        self.assertFalse(
            resolve("ports/android/app/src/main/java/dev/shivampingale/vcport/TrustedNet.kt").exists()
        )
        self.assertFalse(
            resolve(
                "ports/android/app/src/github/java/dev/shivampingale/vcport/UpdateChecker.kt"
            ).exists()
        )
        self.assertFalse(
            resolve(
                "ports/android/app/src/looksgithub/java/dev/shivampingale/vcport/UpdateChecker.kt"
            ).exists()
        )
        self.assertNotIn("ServerSocket", main)
        self.assertNotIn("ServerSocket", checker)

    def test_ios_plist_and_xcodegen(self) -> None:
        plist = read("ports/ios/VCPort/Info.plist")
        yml = read("ports/ios/project.yml")
        self.assertIn(f"<string>{self.port}</string>", plist)
        self.assertIn(f"<string>{self.code}</string>", plist)
        self.assertIn("CFBundleDisplayName", plist)
        self.assertIn("<string>VC Port</string>", plist)
        self.assertIn("<string>dev.shivampingale.vcport</string>", plist)
        self.assertIn("<key>NSAppTransportSecurity</key>", plist)
        self.assertIn("<key>NSAllowsArbitraryLoads</key>", plist)
        self.assertIn("<false/>", plist)
        self.assertIn("<key>VCPortEnableUpdateCheck</key>", plist)
        self.assertIn("<key>VCPortSourceRepo</key>", plist)
        self.assertIn("<key>VCPortUpdateManifest</key>", plist)
        self.assertIn(f"<string>{self.repo}</string>", plist)
        self.assertIn(f"<string>{self.manifest}</string>", plist)
        self.assertIn(f"<string>{self.upstream}</string>", plist)
        self.assertIn(f"<string>{self.commit}</string>", plist)
        self.assertIn("VCPortUpstreamGit", plist)
        self.assertIn("https://github.com/veracrypt/VeraCrypt.git", plist)
        self.assertIn("VCPortUpstreamReleases", plist)
        self.assertIn("MARKETING_VERSION: " + self.port, yml)
        self.assertIn(f"CURRENT_PROJECT_VERSION: {self.code}", yml)
        self.assertIn("PRODUCT_BUNDLE_IDENTIFIER: dev.shivampingale.vcport", yml)
        self.assertIn('iOS: "16.0"', yml)
        self.assertIn("TARGETED_DEVICE_FAMILY: \"1,2\"", yml)
        self.assertIn("CODE_SIGN_IDENTITY: Apple Development", yml)
        self.assertIn("Signing.xcconfig", yml)
        self.assertIn("<key>UILaunchScreen</key>", plist)
        self.assertIn("<key>CFBundleExecutable</key>", plist)
        self.assertIn("UISupportedInterfaceOrientations~ipad", plist)
        self.assertIn("ios/Signing.local.xcconfig", read("ports/.gitignore"))

    def test_ios_update_checker(self) -> None:
        swift = read("ports/ios/VCPort/UpdateChecker.swift")
        pin = read("ports/ios/VCPort/SourcePin.swift")
        view = read_ios_ui()
        self.assertIn("SourcePin.localVersion", swift)
        self.assertIn("This build has no network", swift)
        self.assertNotIn("URLSession", swift)
        self.assertNotIn("TrustedNet", pin)
        self.assertNotIn("Check for updates", view)
        self.assertIn("never downloads or installs", pin)
        self.assertIn("SourcePin.describeBuild", view)
        self.assertIn("does not install itself", view)
        self.assertIn("sync-upstream.sh", read("ports/UPSTREAM.md"))

    def test_official_veracrypt_pin_script(self) -> None:
        import subprocess

        rc = subprocess.run(
            [sys.executable, str(resolve("ports/scripts/check_veracrypt_release.py")), "--pin-only"],
            cwd=ROOT,
            capture_output=True,
            text=True,
        )
        self.assertEqual(rc.returncode, 0, rc.stderr)
        self.assertIn("VeraCrypt_1.26.29", rc.stdout)

    def test_source_pin_script_matches(self) -> None:
        import subprocess

        rc = subprocess.run(
            [sys.executable, str(resolve("ports/scripts/sync_source_pin.py")), "--check"],
            cwd=ROOT,
            capture_output=True,
            text=True,
        )
        self.assertEqual(rc.returncode, 0, rc.stderr)

    def test_foss_flavor_is_production(self) -> None:
        gradle = read("ports/android/app/build.gradle")
        self.assertIn("foss {", gradle)
        self.assertNotIn("fdroid {", gradle)
        self.assertIn(":app:assembleFossRelease", read("ports/android/README.md"))

    def test_changelog_mentions_current(self) -> None:
        log = read("ports/CHANGELOG.md")
        self.assertIn(f"## {self.port}", log)
        notes = resolve(f"ports/android/fastlane/metadata/android/en-US/changelogs/{self.code}.txt")
        self.assertTrue(notes.is_file(), notes)


class NamingAndAttributionTests(unittest.TestCase):
    def test_android_label_is_vc_port(self) -> None:
        strings = read("ports/android/app/src/main/res/values/strings.xml")
        self.assertIn('<string name="app_name">VC Port</string>', strings)
        self.assertIn("truecrypt.org", strings)
        self.assertIn("This app is not named VeraCrypt", strings)
        self.assertIn("shivampingaledev@proton.me", strings)
        self.assertIn("shivampingaledev@gmail.com", strings)
        self.assertFalse(resolve("ports/android/app/src/styled").exists())
        self.assertFalse(resolve("ports/android/app/src/looksgithub").exists())

    def test_notice(self) -> None:
        notice = read("ports/NOTICE")
        self.assertIn("TrueCrypt", notice)
        self.assertIn("not named VeraCrypt", notice)
        self.assertIn("Apache-2.0", notice)

    def test_security_md_contact_and_scope(self) -> None:
        sec = read("SECURITY.md")
        self.assertIn("shivampingaledev@proton.me", sec)
        self.assertIn("shivampingaledev@gmail.com", sec)
        self.assertIn("not unbreakable", sec.lower())
        self.assertIn("TrueCrypt License 3.0", sec)
        self.assertIn("no key escrow", sec.lower())
        self.assertIn("nation-state implant", sec.lower())

    def test_nation_state_apts_are_out_of_scope(self) -> None:
        threat = read("ports/THREAT-MODEL.md")
        self.assertIn("They still win", threat)
        self.assertIn("no key escrow", threat.lower())
        self.assertIn("Unit 8200", threat)
        self.assertIn("foolproof build against", threat.lower())
        self.assertIn("claiming that would be a lie", threat.lower())
        blob = (
            read_android_ui()
            + read_ios_ui()
            + read("ports/android/fastlane/metadata/android/en-US/full_description.txt")
        )
        for claim in (
            "blocks unit 8200",
            "stops lazarus",
            "foolproof against cia",
            "absolutely foolproof",
        ):
            self.assertNotIn(claim, blob.lower())

    def test_public_md_self_sign_and_honest_name(self) -> None:
        public = read("ports/PUBLIC.md")
        foss = read("ports/FOSS.md")
        ios = read("ports/ios/README.md")
        readme = read("ports/README.md")
        for blob in (public, foss, ios, readme):
            self.assertIn("sign", blob.lower())
            self.assertIn("Apple ID", blob)
        self.assertIn("build-phones.sh", foss)
        self.assertIn("VC_PORT_IOS_TEAM", foss)
        self.assertIn("not named VeraCrypt", public)
        self.assertIn("not unbreakable", public.lower())
        self.assertIn("unsigned", public.lower())
        self.assertIn("AltStore", public)
        self.assertIn("downloadURL", public)
        self.assertIn("docs/screenshots", public)
        self.assertNotIn("unbreakable encryption", public.lower())
        self.assertIn("GitHub topics", public)
        self.assertIn("no Google Analytics", public)
        self.assertIn("Do **not** title posts", public)
        self.assertIn("PUBLIC.md", readme)
        self.assertIn("HISTORY.md", readme)
        self.assertIn("one app", readme.lower())
        self.assertIn("Not a second app", readme)
        self.assertIn("docs/screenshots/01-volume.png", readme)
        self.assertIn("docs/screenshots/05-mounted.png", readme)
        self.assertIn("docs/screenshots/08-skin-signal.png", readme)
        self.assertIn("docs/screenshots/ios-01-volume.png", readme)
        self.assertIn("docs/screenshots/ios-05-mounted.png", readme)
        self.assertNotIn("docs/screenshots/05-skin-cyberpunk.png", readme)
        self.assertNotIn("02-wrap.png", readme)
        self.assertNotIn("ios-ipad-volume.png", readme)
        self.assertIn("your Apple ID", readme)
        self.assertNotIn("wrap a file", readme.lower())
        self.assertIn("TrueCrypt License 3.0", readme)
        self.assertIn("OSI", readme)
        self.assertIn("debug-signed", readme.lower())
        self.assertIn("inherit", readme.lower())
        self.assertNotIn("apple silicon extras", readme.lower())
        if FULL_TREE:
            root = read("README.md")
            self.assertNotIn("wrap a file", root.lower())
            self.assertIn("TrueCrypt License 3.0", root)
            self.assertIn("OSI", root)
            self.assertIn("debug-signed", root.lower())
            self.assertIn("inherit", root.lower())
            self.assertNotIn("apple silicon extras", root.lower())

        for blob in (public, readme):
            self.assertIn("internship", blob.lower())
            self.assertIn("teach", blob.lower())
            self.assertIn("hire", blob.lower())
            self.assertIn("No pressure", blob)
        if FULL_TREE:
            root = read("README.md")
            self.assertIn("not unbreakable", root.lower())
            self.assertNotIn("programming noob", root.lower())

    def test_android_readme_documents_provider_is_experimental(self) -> None:
        readme = read("ports/android/README.md")
        self.assertNotIn("DocumentsProvider stub", readme)
        self.assertIn("DocumentsProvider", readme)
        self.assertIn("moylali", readme)
        self.assertIn("https://github.com/moylali/OTGMaster", readme)
        self.assertIn("Nothing auto-mounts", readme)

    def test_contributing_has_item_5(self) -> None:
        text = read("ports/CONTRIBUTING.md")
        self.assertIn("5. Report security issues", text)
        self.assertIn("SECURITY.md", text)
        self.assertIn("9. Do not open drive-by pull requests on official VeraCrypt", text)

    def test_mobile_sources_do_not_brand_as_veracrypt(self) -> None:
        for rel in (
            "ports/android/app/src/main/res/values/strings.xml",
            "ports/ios/VCPort/Info.plist",
            "ports/FOSS.md",
        ):
            text = read(rel)
            self.assertNotRegex(
                text,
                r'name="app_name">VeraCrypt<',
                msg=rel,
            )
            self.assertNotIn("<string>VeraCrypt</string>", text)


class AndroidHighThreatTests(unittest.TestCase):
    def test_main_manifest_offline_and_hardened(self) -> None:
        manifest = read("ports/android/app/src/main/AndroidManifest.xml")
        self.assertNotIn("android.permission.INTERNET", manifest)
        self.assertIn('android:allowBackup="false"', manifest)
        self.assertIn('android:usesCleartextTraffic="false"', manifest)
        self.assertNotIn("excludeFromRecents", manifest)
        self.assertNotIn("finishAndRemoveTask", read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt"))
        self.assertIn("FLAG_SECURE", read("ports/android/app/src/main/java/dev/shivampingale/vcport/Hardening.kt"))
        self.assertIn("fun fit(", read("ports/android/app/src/main/java/dev/shivampingale/vcport/SizeUnits.kt"))
        self.assertIn("SizeUnitPicker", read_android_ui())
        self.assertIn('android:launchMode="singleTask"', manifest)
        self.assertIn('android:exported="false"', manifest)
        self.assertIn("${applicationId}.share", manifest)
        self.assertNotIn("VolumeDocumentsProvider", manifest)
        self.assertNotIn("USB_DEVICE_ATTACHED", manifest)
        self.assertNotIn("MANAGE_EXTERNAL_STORAGE", manifest)
        self.assertIn("network_security_config", manifest)
        self.assertIn("backup_rules", manifest)
        self.assertIn("data_extraction_rules", manifest)
        self.assertIn('android:gwpAsanMode="always"', manifest)
        self.assertIn('android:memtagMode="sync"', manifest)
        self.assertIn('android:allowNativeHeapPointerTagging="true"', manifest)
        self.assertNotIn("WebView", manifest)
        self.assertNotIn("QUERY_ALL_PACKAGES", manifest)
        cmake = read("ports/shared/CMakeLists.txt")
        self.assertIn("-ftrivial-auto-var-init=zero", cmake)
        self.assertIn("-Wl,-z,relro", cmake)
        self.assertIn("-Wl,-z,noexecstack", cmake)

    def test_foss_removes_internet(self) -> None:
        foss = read("ports/android/app/src/foss/AndroidManifest.xml")
        self.assertIn("android.permission.INTERNET", foss)
        self.assertIn('tools:node="remove"', foss)

    def test_looks_flavors_are_gone(self) -> None:
        gradle = read("ports/android/app/build.gradle")
        self.assertNotIn("styled {", gradle)
        self.assertNotIn("looksgithub {", gradle)
        self.assertNotIn("ENABLE_SKINS", gradle)
        self.assertFalse(resolve("ports/android/app/src/styled").exists())
        self.assertFalse(resolve("ports/android/app/src/looksgithub").exists())

    def test_github_flavor_has_no_internet(self) -> None:
        gradle = read("ports/android/app/build.gradle")
        self.assertNotIn("buildConfigField 'boolean', 'ENABLE_UPDATE_CHECK', 'true'", gradle)
        self.assertIn("buildConfigField 'boolean', 'ENABLE_UPDATE_CHECK', 'false'", gradle)
        github = read("ports/android/app/src/github/AndroidManifest.xml")
        self.assertIn("android.permission.INTERNET", github)
        self.assertIn('tools:node="remove"', github)

    def test_network_security_system_cas_only(self) -> None:
        for rel in (
            "ports/android/app/src/main/res/xml/network_security_config.xml",
            "ports/android/app/src/github/res/xml/network_security_config.xml",
        ):
            xml = read(rel)
            self.assertIn('cleartextTrafficPermitted="false"', xml)
            self.assertIn('<certificates src="system"', xml)
            self.assertNotIn('src="user"', xml)

    def test_file_provider_share_only(self) -> None:
        paths = read("ports/android/app/src/main/res/xml/file_paths.xml")
        self.assertIn('path="share/"', paths)
        self.assertNotIn('path="."', paths)
        self.assertNotIn("external-path", paths)
        share = read("ports/android/app/src/main/java/dev/shivampingale/vcport/ShareHelper.kt")
        self.assertIn("stageInShareDir", share)
        self.assertIn("sanitizeKeyfileName", share)

    def test_keyfiles_are_multiple_and_desktop_mount_options(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        for blob in (main, view):
            self.assertIn("Generate keyfile and add", blob)
            self.assertIn("Add keyfiles", blob)
            self.assertIn("Use backup header", blob)
            self.assertIn("TrueCrypt Mode", blob)
            self.assertIn("PIM (0 = default)", blob)
            self.assertNotIn("Save extra keyfile for a computer", blob)
            self.assertNotIn("How it works:", blob)
            self.assertNotIn("Create phone-unlock keyfile", blob)
        self.assertNotIn("Unlock with fingerprint / face", main)
        self.assertNotIn("BiometricVault", main)
        self.assertNotIn("Unlock with Face ID", view)
        self.assertIn("copyOwned", read("ports/android/app/src/main/java/dev/shivampingale/vcport/UnlockFactors.kt"))
        # Fingerprint unlock is shelved; only the leftover cleanup remains.
        self.assertFalse(
            (PORTS / "android/app/src/main/java/dev/shivampingale/vcport/BiometricVault.kt").exists()
        )
        self.assertNotIn("LocalAuthentication", read("ports/ios/VCPort/BiometricStore.swift"))
        self.assertNotIn("NSFaceIDUsageDescription", read("ports/ios/VCPort/Info.plist"))

    def test_backup_excludes_everything(self) -> None:
        backup = read("ports/android/app/src/main/res/xml/backup_rules.xml")
        extract = read("ports/android/app/src/main/res/xml/data_extraction_rules.xml")
        for domain in ("sharedpref", "file", "database"):
            self.assertIn(domain, backup)
            self.assertIn(domain, extract)
        self.assertIn("device-transfer", extract)

    def test_hardening_source_contracts(self) -> None:
        hard = read("ports/android/app/src/main/java/dev/shivampingale/vcport/Hardening.kt")
        self.assertIn("FLAG_SECURE", hard)
        self.assertIn("wipeSessionFiles", hard)
        self.assertIn("vc-in-", hard)
        self.assertIn("fun panic", hard)
        self.assertIn("vc_port_volume_key", hard)
        self.assertNotIn("BiometricVault", hard)
        self.assertNotIn("takePersistableUriPermission", hard)

    def test_pickers_keep_session_across_file_picker(self) -> None:
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        view = read("ports/ios/VCPort/ContentView.swift")
        self.assertIn("holdLockForPicker()", main)
        self.assertNotIn("wrapHold", main)
        self.assertIn("override fun onResume()", main)
        self.assertIn("holdingForPicker", view)
        self.assertNotIn("wrapHold", view)
        self.assertIn("holdLock", view)

    def test_tools_pim_is_wiped_and_not_copied_from_volume(self) -> None:
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        view = read("ports/ios/VCPort/ContentView.swift")
        self.assertNotIn("newPim = pim", main)
        create_wipe = main.split("private fun completeSessionReset")[1].split("private fun wipeRamSecrets()")[0]
        self.assertIn('tabState.intValue = 0', create_wipe)
        leave = main.split("private fun dismountOnLeave()")[1].split("internal fun wipeCreateSecrets(")[0]
        self.assertIn('newPimState.value = "0"', leave)
        ios_wipe = view.split("func completeSessionReset")[1].split("func clearMountOptions()")[0]
        self.assertIn('newPim = "0"', ios_wipe)
        ios_leave = view.split("func dismountOnLeave()")[1].split("func isTemporaryContainer")[0]
        self.assertIn('newPim = "0"', ios_leave)

    def test_volume_unlock_form_wiped_after_successful_open(self) -> None:
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        view = read("ports/ios/VCPort/ContentView.swift")
        self.assertIn("lastUnlockPassword", main)
        self.assertIn("lastUnlockPassword", view)
        self.assertIn("private fun wipeUnlockForm()", main)
        self.assertIn("func wipeUnlockForm()", view)
        self.assertIn("rememberUnlock(text, pimText, uriKey)", main)
        self.assertIn("rememberUnlock(text, pimText, key:", view)
        android_open = main.split("private fun openVolumeWithFactors")[1].split("internal fun handleIncoming")[0]
        self.assertNotIn("unlockPassword(", android_open)
        self.assertIn("wipeUnlockForm()", android_open)
        ios_open = view.split("func startOpenVolume()")[1].split("func wipeFile")[0]
        self.assertNotIn("unlockPassword()", ios_open)
        self.assertIn("wipeUnlockForm()", ios_open)
        self.assertIn("unlockPassword(password, useTextPassword)", main)
        self.assertIn("unlock.pim", view)
        leave = main.split("private fun dismountOnLeave()")[1].split("internal fun wipeCreateSecrets(")[0]
        self.assertIn("forgetUnlock()", leave)
        ram = main.split("private fun wipeRamSecrets()")[1].split("private fun resetCreateWizard()")[0]
        self.assertIn("forgetUnlock()", ram)
        ios_leave = view.split("func dismountOnLeave()")[1].split("func isTemporaryContainer")[0]
        self.assertIn("forgetUnlock()", ios_leave)
        ios_lock = view.split("func lockSession")[1].split("func panicWipe")[0]
        self.assertIn("MountReport.lockStatus", ios_lock)
        self.assertIn("completeSessionReset(reported)", ios_lock)
        ios_complete = view.split("func completeSessionReset")[1].split("func clearMountOptions()")[0]
        self.assertIn("forgetUnlock()", ios_complete)
        form = main.split("private fun wipeUnlockForm()")[1].split("/**")[0]
        self.assertNotIn("keyfileUrisState", form)
        ios_form = view.split("func wipeUnlockForm()")[1].split("func currentUnlockPaths()")[0]
        self.assertNotIn("keyfileURLs", ios_form)

    def test_choose_container_keeps_session_and_shows_name(self) -> None:
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        view = read_ios_ui()
        self.assertIn("Selected: $containerLabel", read("ports/android/app/src/main/java/dev/shivampingale/vcport/OpenVolumeForm.kt"))
        self.assertNotIn('label = { Text("Container path") }', main)
        self.assertNotIn("bindContainerFd", main)
        self.assertIn("ensureContainerPath", main)
        self.assertIn("containerPathUsable", main)
        bind = main.split("private fun bindContainer")[1].split("private fun openVolumeWithFactors")[0]
        self.assertIn("copyToCache(uri)", bind)
        self.assertNotIn("/proc/self/fd", bind)
        self.assertIn("Selected: \\(containerName ?? url.lastPathComponent)", view)
        self.assertIn("ingestPickedContainer", view)
        self.assertIn("ensureContainerURL", view)

    def test_wipe_create_secrets_after_save_drops_selected_volume(self) -> None:
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        view = read("ports/ios/VCPort/ContentView.swift")
        saver = main.split("val createSaver")[1].split("val toolSaver")[0]
        self.assertIn("wipeCreateSecrets(", saver)
        self.assertIn("copyFileToUri", saver)
        self.assertNotIn("copyContainerAsync", saver)
        self.assertIn("Session cleared", saver)
        self.assertIn("Choose a volume", saver)
        self.assertIn("savedName", saver)
        self.assertNotIn("Type the volume password and Open volume", saver)
        wipe = main.split("internal fun wipeCreateSecrets(")[1].split("private fun completeSessionReset")[0]
        self.assertIn("completeSessionReset(statusMessage)", wipe)
        complete = main.split("private fun completeSessionReset")[1].split("private fun wipeRamSecrets()")[0]
        self.assertIn("pathState.value = \"\"", complete)
        self.assertIn("containerUriState.value = null", complete)
        self.assertIn("basketUrisState.value = emptyList()", main.split("private fun wipeRamSecrets()")[1].split("private fun resetCreateWizard()")[0])
        self.assertIn('createPasswordState.value = ""', main.split("private fun wipeRamSecrets()")[1].split("private fun resetCreateWizard()")[0])
        self.assertIn("sessionResetPulseState.intValue++", complete)
        self.assertIn('File(cacheDir, "containers")', main)
        self.assertIn("KeyfileIo.uniqueNamed", main)
        copy = main.split("internal fun copyToCache")[1].split("\n}")[0]
        self.assertIn("uniqueNamed", copy)
        self.assertNotIn("File(cacheDir, name)", copy)
        ios_save = view.split("SystemFiles.exportCopy(url: dest)")[1].split("func openVolume()")[0]
        self.assertIn("wipeCreateSecrets(", ios_save)
        self.assertNotIn("containerURL = dest", ios_save)
        self.assertNotIn("containerURL = saved", ios_save)
        self.assertIn("Session cleared", ios_save)
        self.assertIn("Choose a volume", ios_save)
        ios_wipe = view.split("func wipeCreateSecrets(")[1].split("func completeSessionReset")[0]
        self.assertIn("completeSessionReset(statusMessage)", ios_wipe)
        ios_complete = view.split("func completeSessionReset")[1].split("func clearMountOptions()")[0]
        self.assertIn("containerURL = nil", ios_complete)
        self.assertIn("basketURLs = []", ios_complete)
        self.assertIn("selectedTab = 0", ios_complete)
        self.assertIn("sessionResetPulse += 1", ios_complete)
        theme = read("ports/android/app/src/main/java/dev/shivampingale/vcport/VcPortTheme.kt")
        self.assertIn('testTag("session_reset_banner")', theme)
        self.assertIn("resetPulse", theme)
        self.assertIn("MountLeave.status", main)
        self.assertIn("MountLeave.status", view)
        self.assertIn(
            "Create form kept",
            read("ports/android/app/src/main/java/dev/shivampingale/vcport/MountLeave.kt"),
        )
        self.assertIn(
            "Create form kept",
            read("ports/ios/VCPort/MountLeave.swift"),
        )

    def test_session_reset_after_dismount(self) -> None:
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        view = read("ports/ios/VCPort/ContentView.swift")
        lock = main.split("private fun lockSession")[1].split("private fun panicWipe")[0]
        self.assertIn("MountReport.lockStatus", lock)
        self.assertIn("completeSessionReset(reported)", lock)
        self.assertIn("Session cleared", lock)
        ios_lock = view.split("func lockSession")[1].split("func panicWipe")[0]
        self.assertIn("MountReport.lockStatus", ios_lock)
        self.assertIn("completeSessionReset(reported)", ios_lock)
        self.assertIn("selectedTab = 0", view.split("func completeSessionReset")[1].split("func clearMountOptions()")[0])
        finish = main.split("private fun finishDismountAt")[1].split("private fun dismountMountedAt")[0]
        self.assertIn("completeSessionReset(", finish)
        ios_finish = view.split("private func finishDismountAt")[1].split("func persistActiveMount")[0]
        self.assertIn("completeSessionReset(", ios_finish)

    def test_create_quick_and_full_format_choice(self) -> None:
        header = read("ports/shared/vc_mobile.h")
        mobile = read("ports/shared/vc_mobile.cpp")
        self.assertIn("full_format", header)
        self.assertIn("format_fill_data_area", mobile)
        self.assertIn("Full format", mobile)
        create = mobile.split("int vc_create_volume")[1].split("catch (PasswordException")[0]
        self.assertIn("outerFull, 0, 0", create)
        self.assertIn("including the nested", create)
        volume = read("ports/shared/test_volume_main.cpp")
        self.assertIn("quick format left the unused part of the volume empty", volume)
        self.assertIn("full format filled the volume", volume)
        self.assertIn("full format filled the nested free space", volume)
        main = read_android_ui()
        view = read_ios_ui()
        self.assertIn('testTag("create_full_format")', main)
        self.assertIn("create_full_format", view)
        self.assertIn("Quick format is default", main)
        self.assertIn("Quick format is default", view)
        self.assertIn("createFullFormatState", main)
        self.assertIn("createFullFormatState.value = false", main)
        self.assertIn("fullFormat", read("ports/android/app/src/main/java/dev/shivampingale/vcport/NativeBridge.kt"))
        self.assertIn("full_format", read("ports/shared/android_jni.cpp"))

    def test_mounted_tab_slot_column_on_android_and_ios(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        self.assertIn('testTag("tab_mounted")', main)
        self.assertIn("Text(\"Mounted\")", main)
        self.assertIn("MOUNT_SLOTS = 8", main)
        self.assertIn("mount_slot_", main)
        self.assertIn("Select files", main)
        self.assertIn("Tap one or more files", main)
        self.assertIn("Switch to it on the Mounted tab.", main)
        self.assertIn("tabState.intValue = 2", main)
        self.assertIn("Label(\"Mounted\"", view)
        self.assertIn("mountSlots = 8", view)
        self.assertIn("Select files", view)
        self.assertIn("Tap one or more files", view)
        self.assertIn("Switch to it on the Mounted tab.", view)
        self.assertIn("selectedTab = 2", view)
        self.assertIn("slots are this session only", main.lower())
        self.assertIn("slots are this session only", view.lower())
        form = read("ports/android/app/src/main/java/dev/shivampingale/vcport/OpenVolumeForm.kt")
        self.assertIn("open_volume_form", form)
        self.assertIn("BindOpenVolumeForm", main)
        self.assertIn("mounted_open_dialog", main)
        self.assertIn("showOpenAnother", main)
        self.assertNotIn("openingAnother", main)
        self.assertNotIn("open_another_password", main)
        self.assertIn("openVolumeForm(mountedSlot:", view)
        self.assertIn("open_volume_form", view)
        self.assertIn(".sheet(isPresented: $showOpenAnother)", view)
        self.assertNotIn('alert("Open another container"', view)
        self.assertNotIn("if showOpenAnother || mountedVolumes.isEmpty", view)

    def test_hash_and_pim_show_progress_not_background(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        android_hash = main.split("internal fun hashVaultFiles")[1].split("private fun mkdirInVolume")[0]
        self.assertIn("NativeBridge.setProgress", android_hash)
        self.assertIn("hashResultState", android_hash)
        self.assertIn("hashResultState.value = \"\"", android_hash)
        ios_hash = view.split("func hashSelectedInVolume()")[1].split("func wipeFreeSpace()")[0]
        self.assertIn("setProgress", ios_hash)
        self.assertIn("hashResult", ios_hash)
        self.assertIn("hashResult = \"\"", ios_hash)
        self.assertIn("hashResult = \"\"", view.split("func reloadDir")[1].split("func joinDir")[0])
        self.assertIn("hashResult = \"\"", view.split("func selectMount")[1].split("func dismountMountedAt")[0])
        self.assertIn("pim_estimate_result", main)
        self.assertIn("pim_estimate_result", view)
        self.assertIn("closeOpenVolumes", main)
        self.assertIn("closeOpenVolumes", view)
        self.assertIn("Estimating header iterations", main)
        self.assertIn("Estimating header iterations", view)

    def test_dismount_slot_saves_container_before_close(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        android_save = main.split("private fun saveMountedContainer")[1].split("private fun saveAllMountedSync")[0]
        self.assertIn("saveCacheToUri", android_save)
        android = main.split("private fun dismountMountedAt")[1].split("internal fun closeMountedVolume")[0]
        self.assertIn("Saving and dismounting", android)
        self.assertIn("saveMountedContainer", android)
        ios = view.split("func dismountMountedAt")[1].split("func transferBetweenVolumes")[0]
        self.assertIn("Saving and dismounting", ios)
        self.assertIn("saveAndCloseMounted", ios)
        self.assertIn("writeBackMountedCache", view)
        self.assertIn("sourceURL", view.split("struct MountedVolume")[1].split("struct ContentView")[0])

    def test_auto_save_after_volume_import(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        android_import = main.split("private fun importFromDevice")[1].split("private fun exportToDevice")[0]
        self.assertIn("autoSaveSaveWarning", android_import)
        ios_import = view.split("func importFromDevice")[1].split("func copySelectedToDevice")[0]
        self.assertIn("autoSaveSaveWarning", ios_import)
        self.assertIn("KeyfileIo.wipe", android_import)
        self.assertIn("wipeFile(temp)", ios_import)
        self.assertIn("volumeBytesForBasket(asked", main.split("LaunchedEffect(basketUris")[1].split("var entropyPercent")[0])
        self.assertIn("volumeBytesForBasket(asked:", view.split("func syncCreateSizeFromBasket")[1].split("func volumeBytesForBasket")[0])
        self.assertIn("flushVolume", read("ports/android/app/src/main/java/dev/shivampingale/vcport/NativeBridge.kt"))
        self.assertIn("vc_flush_volume", read("ports/shared/vc_mobile.h"))
        self.assertIn("flush(", read("ports/ios/VCPort/VcMobileBridge.swift"))

    def test_mount_container_persistence_regressions(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        leave = main.split("private fun dismountOnLeave()")[1].split("internal fun wipeCreateSecrets(")[0]
        self.assertIn("saveAllMountedSync", leave)
        self.assertNotIn("closeMountedVolume()", leave)
        panic = main.split("private fun panicWipe()")[1].split("internal fun beginWork")[0]
        self.assertIn("closeMountedVolume()", panic)
        self.assertNotIn("saveAllMountedSync", panic)
        self.assertNotIn("autoSaveSaveWarning", panic)
        ios_leave = view.split("func dismountOnLeave()")[1].split("func isTemporaryContainer")[0]
        self.assertIn("saveAndCloseMounted", ios_leave)
        ios_panic = view.split("func panicWipe()")[1].split("func startInAppPreview")[0]
        self.assertIn("closeVolume()", ios_panic)
        self.assertNotIn("autoSaveSaveWarning", ios_panic)
        xfer = main.split("internal fun transferBetweenVolumes")[1].split("private fun refreshMountedListing")[0]
        self.assertIn("autoSaveSaveWarning", xfer)
        ios_xfer = view.split("func transferBetweenVolumes")[1].split("func refreshMountedListing")[0]
        self.assertIn("autoSaveSaveWarning", ios_xfer)
        mkdir_android = main.split("private fun mkdirInVolume")[1].split("private fun renameVaultEntry")[0]
        self.assertIn("autoSaveSaveWarning", mkdir_android)
        mkdir_ios = view.split("func mkdirInVolume")[1].split("func renameSelected")[0]
        self.assertIn("autoSaveSaveWarning", mkdir_ios)
        self.assertIn("hashResult = \"\"", main.split("LaunchedEffect(dirPath, handle, activeMountIndex)")[1].split("if (tab == 2)")[0])
        lock = main.split("private fun lockSession")[1].split("private fun panicWipe")[0]
        self.assertIn("saveMountedContainer", lock)

    def test_experimental_otg_flavors_no_bio(self) -> None:
        foss = read("ports/android/app/src/foss/AndroidManifest.xml")
        github = read("ports/android/app/src/github/AndroidManifest.xml")
        gradle = read("ports/android/app/build.gradle")
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        main += read("ports/android/app/src/main/java/dev/shivampingale/vcport/OpenVolumeForm.kt")
        self.assertIn("VolumeDocumentsProvider", foss)
        self.assertIn("VolumeDocumentsProvider", github)
        self.assertNotIn("USE_BIOMETRIC", foss)
        self.assertNotIn("USE_BIOMETRIC", github)
        self.assertNotIn("ENABLE_BIOMETRIC", gradle)
        self.assertNotIn("androidx.biometric", gradle)
        self.assertIn("Nothing auto-mounts", main)
        self.assertIn("ENABLE_OTG_DISK", gradle)
        self.assertIn("OtgVolumePanel", main)
        self.assertIn("moylali", read("ports/android/app/src/main/java/dev/shivampingale/vcport/OtgUsb.kt"))
        self.assertIn("/vcport-otg-dev/", read("ports/android/app/src/main/java/dev/shivampingale/vcport/OtgBlockStore.kt"))
        self.assertIn("bindFile", read("ports/android/app/src/main/java/dev/shivampingale/vcport/OtgBlockStore.kt"))
        # #16: test hooks live in androidTest, not in the shipped activity.
        hooks = read("ports/android/app/src/androidTest/java/dev/shivampingale/vcport/MainActivityTestHooks.kt")
        self.assertIn("testingInjectFakeUsb", hooks)
        self.assertNotIn("testingInjectFakeUsb", main)
        panel = read("ports/android/app/src/main/java/dev/shivampingale/vcport/OtgVolumePanel.kt")
        self.assertIn("testTag(\"scan_usb\")", panel)
        self.assertIn("testTag(\"otg_partition\")", panel)
        self.assertIn("Select USB device", panel)
        self.assertIn("USB devices", panel)
        self.assertIn("testTag(\"usb_device\")", panel)
        self.assertIn("testTag(\"usb_select_prompt\")", panel)
        self.assertIn("requestPermission", read("ports/android/app/src/main/java/dev/shivampingale/vcport/OtgUsb.kt"))
        self.assertIn("EXTRA_PERMISSION_GRANTED", read("ports/android/app/src/main/java/dev/shivampingale/vcport/OtgUsb.kt"))
        self.assertIn("addPermittedUsbDevice", main)
        self.assertIn("USB permission denied", main)
        self.assertIn("testingPreviewUsbSelect", hooks)
        self.assertIn("testingFinishUsbPermission", hooks)
        self.assertIn("class FakeUsbUiTest", read("ports/android/app/src/androidTest/java/dev/shivampingale/vcport/FakeUsbUiTest.kt"))
        self.assertIn("class UiWalkSuite", read("ports/android/app/src/androidTest/java/dev/shivampingale/vcport/UiWalkSuite.kt"))
        walk = read("ports/scripts/run-ui-walk.sh")
        self.assertIn("UiWalkSuite", walk)
        self.assertIn("android-dev.sh", walk)
        self.assertIn("vcport_ensure_emulator", walk)
        self.assertIn("vcport_resolve_java", read("ports/scripts/android-dev.sh"))
        emu = read("ports/scripts/android-dev.sh")
        self.assertIn("no-snapshot-load", emu)
        self.assertIn("swiftshader_indirect", emu)
        self.assertIn("nohup", emu)
        self.assertIn("do not start a second emulator", emu)
        self.assertIn("sys.boot_completed", emu)
        self.assertIn("OtgAbsentAndPreviewTests", walk)
        self.assertIn("lockSession()", read("ports/ios/VCPortTests/OtgAbsentAndPreviewTests.swift"))
        self.assertIn("Whole-disk Open is not on iPhone", read_ios_ui())
        self.assertIn("enableOtgDisk: Bool { false }", read("ports/ios/VCPort/FossConfig.swift"))
        self.assertIn("class OtgAbsentAndPreviewTests", read("ports/ios/VCPortTests/OtgAbsentAndPreviewTests.swift"))
        self.assertIn("phase 2 probe MBR", read("ports/shared/test_otg_usb_main.cpp"))
        self.assertIn("phase 12 no auto-mount", read("ports/shared/test_otg_usb_main.cpp"))
        self.assertIn("vc_otg_usb_test", read("ports/shared/CMakeLists.txt"))
        self.assertNotIn("/proc/self/fd/${", main)
        cite = read("ports/docs/OTG-MASTER.md")
        self.assertIn("https://github.com/moylali/OTGMaster", cite)
        self.assertIn("moylali", cite)
        self.assertIn("GPL-2.0-or-later", cite)
        self.assertIn("no auto-mount", cite.lower())
        self.assertFalse("USB_DEVICE_ATTACHED" in foss)
        self.assertFalse("USB_DEVICE_ATTACHED" in github)

    def test_in_app_preview_stays_inside_app(self) -> None:
        android = read("ports/android/app/src/main/java/dev/shivampingale/vcport/InAppPreview.kt")
        ios = read("ports/ios/VCPort/InAppPreview.swift")
        main = read_android_ui()
        view = read_ios_ui()
        gradle = read("ports/android/app/build.gradle")
        self.assertIn("ENABLE_IN_APP_PREVIEW", gradle)
        self.assertIn("View in app", main)
        self.assertIn("View in app", view)
        self.assertIn("testTag(\"view_in_app\")", main)
        self.assertIn("testTag(\"in_app_preview\")", android)
        self.assertIn("portTag(\"view_in_app\")", view)
        self.assertNotIn("Intent.ACTION_VIEW", android)
        self.assertNotIn("startActivity(", android)
        self.assertNotIn("UIDocumentInteractionController", ios)
        self.assertNotIn("QuickLook", ios)
        self.assertIn("InAppPreview.DIR", read("ports/android/app/src/main/java/dev/shivampingale/vcport/Hardening.kt"))
        self.assertIn("InAppPreview.wipe()", view)
        self.assertIn("VCPortEnableInAppPreview", read("ports/ios/VCPort/Info.plist"))
        self.assertIn("previewTextFromVolumeAndUsbSlot", read("ports/android/app/src/androidTest/java/dev/shivampingale/vcport/InAppPreviewTest.kt"))
        self.assertIn("testPreviewTextFromVolume", read("ports/ios/VCPortTests/InAppPreviewTests.swift"))

    def test_android_usb_unplug_flush_and_save_guard(self) -> None:
        base = "ports/android/app/src/main/java/dev/shivampingale/vcport/"
        msc = read(base + "UsbMassStorage.kt")
        store = read(base + "OtgBlockStore.kt")
        parts = read(base + "OtgPartitions.kt")
        main = read(base + "MainActivity.kt")
        usb = read(base + "OtgUsb.kt")
        save = read(base + "SafeSave.kt")
        # #19: bounded block sizes, 16-byte commands for big disks, checked math.
        self.assertIn("SUPPORTED_BLOCK_SIZES = setOf(512, 1024, 2048, 4096)", msc)
        self.assertIn("SA_READ_CAPACITY_16", msc)
        self.assertIn("OP_READ_16", msc)
        self.assertIn("OP_SYNCHRONIZE_CACHE_10", msc)
        # A flush counts only when the drive says so; a changed card ends the
        # drive; writes a reset may drop are kept and written again.
        flush = msc.split("override fun flush()")[1].split("override fun close()")[0]
        self.assertIn("e.unsupported", flush)
        self.assertNotIn("CheckCondition", flush)
        self.assertIn("ASC_MEDIUM_CHANGED", msc)
        self.assertIn("replayUnflushed()", msc)
        self.assertIn("USBDEVFS_CLEAR_HALT", read("ports/shared/android_jni.cpp"))
        self.assertIn("MAX_GPT_ENTRIES = 128", parts)
        self.assertIn("multiplyExact", parts)
        # Slots drain IO before close, and fail fast after unplug.
        self.assertIn("drainTimeoutMs", store)
        self.assertIn("fun markDeviceGone", store)
        self.assertIn("fun nativeFlush", store)
        self.assertIn("ACTION_USB_DEVICE_DETACHED", usb)
        self.assertIn("onUsbDeviceLost", main)
        self.assertIn("recheckUsbSlots()", main)
        self.assertIn("forgetUsbDevices()", main)
        # Native: File::Flush reaches the stick; JNI threads detach (#56).
        self.assertIn("vc_otg_flush", read("ports/overlay/src/Platform/Unix/File.cpp"))
        self.assertIn("DetachCurrentThread", read("ports/shared/android_jni.cpp"))
        self.assertIn("phase 11b stick unplugged mid-write", read("ports/shared/test_otg_usb_main.cpp"))
        # SAF save-back refuses a source changed elsewhere and keeps unsaved work.
        self.assertIn("class SourceChangedException", save)
        self.assertIn("SaveBack.CHANGED", main)
        self.assertIn("unsaved_retry", main)
        # No trace: no persisted grants or source fingerprints.
        self.assertNotIn("takePersistableUriPermission", main)
        self.assertNotIn("getSharedPreferences", store + msc)

    def test_otg_merge_switches_are_modular(self) -> None:
        cmake = read("ports/shared/CMakeLists.txt")
        gradle = read("ports/android/app/build.gradle")
        docs = read("ports/docs/OTG-MASTER.md")
        self.assertIn("option(VC_PORT_OTG", cmake)
        self.assertIn("ENABLE_OTG_DISK", gradle)
        self.assertIn("vc_otg_stub.cpp", cmake)
        self.assertIn("OtgVolumePanel.kt", docs)
        self.assertIn("ship on `master`", docs)
        self.assertIn("ignored", docs.lower())

    def test_no_gms_firebase_play_integrity(self) -> None:
        blob = ""
        for path in (PORTS / "android").rglob("*"):
            if path.suffix.lower() in {".gradle", ".kts", ".properties"}:
                blob += path.read_text(encoding="utf-8", errors="ignore")
        for needle in (
            "com.google.firebase",
            "play-services",
            "PlayIntegrity",
            "SafetyNet",
            "crashlytics",
        ):
            self.assertNotIn(needle, blob)

    def test_compelled_biometrics_copy(self) -> None:
        main = read_android_ui()
        self.assertIn("compelled", main.lower())
        self.assertIn("not unbreakable", main.lower())
        threat = read("ports/THREAT-MODEL.md")
        self.assertIn("no key escrow", threat.lower())
        self.assertIn("They still win", threat)

    def test_about_has_cypherpunk_quote(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        for blob in (main, view):
            self.assertIn("We must defend our own privacy if we expect to have any", blob)
            self.assertIn("Eric Hughes", blob)
            self.assertIn("https://github.com/ShivamPingaleDev/Veracrypt_port", blob)
            self.assertIn("shivampingaledev@proton.me", blob)
            self.assertNotIn("github.com/sponsors", blob)
            self.assertNotIn("programming noob", blob.lower())
            self.assertNotIn("internship", blob.lower())
            self.assertNotIn("Not on this phone", blob)
            self.assertNotIn("Root / jailbreak", blob)
        self.assertNotIn("LocalUriHandler", main)
        self.assertNotIn("openUri", main)
        self.assertNotIn("Link(\"Repo\"", view)
        self.assertNotIn("Link(\"Sponsor\"", view)

    def test_never_save_history_is_default(self) -> None:
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        theme = read("ports/android/app/src/main/java/dev/shivampingale/vcport/VcPortTheme.kt")
        hardening = read("ports/android/app/src/main/java/dev/shivampingale/vcport/Hardening.kt")
        self.assertIn("KeyboardType.Password", theme)
        self.assertIn("autoCorrect = false", theme)
        self.assertIn("IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS", hardening)

    def test_create_defaults_match_desktop_wizard(self) -> None:
        bridge = read("ports/android/app/src/main/java/dev/shivampingale/vcport/NativeBridge.kt")
        main = read_android_ui()
        ios = read("ports/ios/VCPort/VcMobileBridge.swift")
        view = read_ios_ui()
        blob = bridge + main + ios + view
        self.assertIn("AES(Twofish(Serpent))", blob)
        self.assertIn("HMAC-SHA-512", blob)
        self.assertIn("HMAC-BLAKE2s-256", blob)
        self.assertIn("HMAC-Whirlpool", blob)
        self.assertIn("HMAC-Streebog", blob)
        self.assertIn("Argon2", blob)
        self.assertIn("Kuznyechik(Serpent(Camellia))", blob)
        self.assertIn("Serpent(Twofish(AES))", blob)
        self.assertIn("DEFAULT_CIPHER", bridge)
        self.assertIn("defaultCipher", ios)
        native = read("ports/shared/vc_mobile.cpp")
        self.assertIn("AES(Twofish(Serpent))", native)
        self.assertIn("HMAC-SHA-512", native)
        self.assertIn("standard VeraCrypt", main)
        self.assertIn("copyOwned", read("ports/android/app/src/main/java/dev/shivampingale/vcport/UnlockFactors.kt"))
        self.assertIn("standard VeraCrypt", view)
        self.assertIn("vc_entropy_add", native)
        self.assertIn("hidden_size_bytes", native)
        self.assertIn("Move your finger", main)
        self.assertIn("Nested volume", main)
        self.assertIn("Move your finger", view)
        self.assertIn("Nested volume", view)
        form = read("ports/android/app/src/main/java/dev/shivampingale/vcport/CreateVolumeForm.kt")
        saved = form.split("onSaved = {", 1)[1].split("}", 1)[0]
        self.assertIn("NativeBridge.resetEntropy()", saved)
        self.assertIn("entropyPercent = 0", saved)
        pad = read("ports/android/app/src/main/java/dev/shivampingale/vcport/VcPortTheme.kt")
        self.assertIn("if (percent == 0) marks.clear()", pad)
        created = view.split("if rc != 0 {", 1)[1].split("pendingCreateURL = dest", 1)[0]
        self.assertIn("entropyPercent = 0", created)
        self.assertIn("entropyMarks = []", created)
        self.assertIn("VcMobileBridge.resetEntropy()", created)


class IosHighThreatTests(unittest.TestCase):
    def test_privacy_manifest_no_tracking(self) -> None:
        privacy = read("ports/ios/VCPort/PrivacyInfo.xcprivacy")
        self.assertIn("<key>NSPrivacyTracking</key>", privacy)
        self.assertIn("<false/>", privacy)
        self.assertIn("<key>NSPrivacyCollectedDataTypes</key>", privacy)
        self.assertIn("<array/>", privacy)

    def test_xcconfig_comments_have_no_include(self) -> None:
        # XcodeGen follows include lines even inside // comments; a commented
        # self-include in EnhancedSecurity.xcconfig crashed xcodegen in CI.
        for path in sorted((ROOT / "ports/ios").glob("*.xcconfig")):
            for line in path.read_text(encoding="utf-8").splitlines():
                if line.lstrip().startswith("//"):
                    self.assertNotIn("#include", line, f"{path.name}: {line}")

    def test_ios_memory_tagging_default_and_warning(self) -> None:
        import plistlib
        with open(ROOT / "ports/ios/EnhancedSecurity.entitlements", "rb") as f:
            ent = plistlib.load(f)
        base = "com.apple.security.hardened-process"
        self.assertIs(ent[base], True)
        self.assertEqual(ent[base + ".enhanced-security-version-string"], "2")
        self.assertIs(ent[base + ".checked-allocations"], True)
        self.assertIs(ent[base + ".checked-allocations.soft-mode"], True)
        with open(ROOT / "ports/ios/VCPort/VCPort.entitlements", "rb") as f:
            self.assertEqual(ent["keychain-access-groups"], plistlib.load(f)["keychain-access-groups"])
        self.assertIn('#include "EnhancedSecurity.xcconfig"', read("ports/ios/Signing.xcconfig"))
        # The unsigned IPA has no entitlements, so it must not claim tagging.
        self.assertIn("VC_EXTRA_SWIFT_FLAGS= ", read("ports/ios/build-unsigned-ipa.sh"))
        self.assertIn("not tested on real hardware", read("ports/ios/VCPort/VcMobileBridge.swift"))
        self.assertIn("not tested on real hardware", read("ports/ios/README.md"))

    def test_entitlements_keychain_only(self) -> None:
        ent = read("ports/ios/VCPort/VCPort.entitlements")
        self.assertIn("keychain-access-groups", ent)
        self.assertIn("dev.shivampingale.vcport", ent)
        self.assertNotIn("com.apple.developer.networking.networkextension", ent)
        self.assertNotIn("icloud", ent.lower())

    def test_ios_has_no_whole_disk_usb(self) -> None:
        view = read_ios_ui()
        foss = read("ports/ios/VCPort/FossConfig.swift")
        native = read("ports/ios/build-native.sh")
        cmake = read("ports/shared/CMakeLists.txt")
        self.assertIn("See OTG Master", view)
        self.assertNotIn("moylali", view)
        self.assertNotIn("github.com/moylali", view)
        self.assertNotIn("Scan USB", view)
        self.assertNotIn("/vcport-otg-dev", view)
        self.assertIn("enableOtgDisk: Bool { false }", foss)
        self.assertIn("-DVC_PORT_OTG=OFF", native)
        self.assertIn("CMAKE_SYSTEM_NAME STREQUAL \"iOS\"", cmake)
        self.assertIn("vc_otg_stub.cpp", cmake)
        self.assertIn("View in app", view)
        self.assertIn("enableInAppPreview", foss)

    def test_compelled_biometrics_copy(self) -> None:
        view = read_ios_ui()
        self.assertIn("compelled", view.lower())
        self.assertIn("not unbreakable", view.lower())
        self.assertIn("Panic", view)
        threat = read("ports/THREAT-MODEL.md")
        self.assertIn("no key escrow", threat.lower())
        self.assertIn("They still win", threat)

    def test_never_save_history_is_default(self) -> None:
        view = read_ios_ui()
        fields = read("ports/ios/VCPort/FactorFields.swift")
        self.assertIn("func neverSaveHistory()", view)
        self.assertIn("textContentType(.oneTimeCode)", view)
        self.assertIn("SecureField(", fields)
        self.assertIn(".neverSaveHistory()", fields)
        self.assertNotIn("SecureField(", view)
        self.assertGreaterEqual(view.count("passwordAndPim("), 5)


class MobileSrcOverlayTests(unittest.TestCase):
    def test_phone_src_hunks_stay(self) -> None:
        if not FULL_TREE:
            self.skipTest("src/ lives in Veracrypt_port")
        official = read("src/Platform/Unix/File.cpp")
        overlay = read("ports/overlay/src/Platform/Unix/File.cpp")
        self.assertNotIn("TC_IOS", official)
        self.assertIn("TC_IOS", overlay)
        keyfile = read("src/Volume/Keyfile.cpp")
        self.assertIn("Common/SecurityToken.h", keyfile)
        self.assertNotIn("TC_ANDROID", keyfile)
        self.assertIn("TC_PORT_NO_TOKEN", read("ports/overlay/src/Common/SecurityToken.h"))
        self.assertIn("TC_PORT_NO_TOKEN", read("ports/overlay/src/Common/EMVToken.h"))

    def test_no_desktop_fork_extras(self) -> None:
        if not FULL_TREE:
            self.skipTest("src/ lives in Veracrypt_port")
        self.assertFalse(resolve("archive/desktop").exists())
        self.assertFalse(resolve("src/Main/OfflineUpdate.cpp").exists())
        self.assertFalse(resolve("src/Main/PortFileWrap.cpp").exists())
        self.assertFalse(resolve("src/Main/MacOSXBiometric.h").exists())
        self.assertNotIn("PortFileWrap", read("src/Main/Forms/MainFrame.cpp"))
        self.assertNotIn("StayOffline", read("src/Main/UserPreferences.h"))


class CrossPortGuiParityTests(unittest.TestCase):
    """Same discussed features must appear in every device GUI."""

    def test_wrap_panic_share_stay_offline_on_android(self) -> None:
        main = read_android_ui()
        self.assertIn("Panic wipe", main)
        self.assertNotIn("Decrypt wrap", main)
        self.assertNotIn("Leftover wrap", main)
        self.assertIn("Share encrypted", main)
        self.assertIn("Stay offline", main)
        self.assertIn("compelled", main.lower())
        self.assertIn("Copy once", main)
        self.assertIn("generatePassword(64)", main)
        self.assertIn("64-character password", main)
        lock = main.split("private fun lockSession")[1].split("private fun panicWipe")[0]
        # #60: Dismount / idle / lock / wipe clear only our own copied password;
        # Home (dismountOnLeave) keeps it for pasting into Notes.
        self.assertIn("SensitiveClipboard.forgetOwn(this)", lock)
        self.assertNotIn("SensitiveClipboard.forget(", lock)
        leave = main.split("private fun dismountOnLeave()")[1].split("\n    }\n")[0]
        self.assertNotIn("SensitiveClipboard.forget", leave)
        onstop = main.split("override fun onStop()")[1].split("internal fun closeMountedVolume()")[0]
        self.assertIn("dismountOnLeave()", onstop)
        self.assertNotIn("lockSession()", onstop)
        self.assertIn("Create form kept", main)
        self.assertIn('testTag("copy_once")', main)
        self.assertIn('passwordTag = "create_password"', main)

    def test_wrap_panic_share_stay_offline_on_ios(self) -> None:
        view = read_ios_ui()
        self.assertIn("Panic wipe", view)
        self.assertNotIn("Decrypt wrap", view)
        self.assertNotIn("Leftover wrap", view)
        self.assertIn("Share encrypted file", view)
        self.assertIn("Stay offline", view)
        self.assertIn("compelled", view.lower())
        self.assertIn("Copy once", view)
        self.assertIn("64-character password", view)
        lock = view.split("func lockSession")[1].split("func panicWipe")[0]
        self.assertIn("SensitivePaste.forgetOwn()", lock)
        self.assertNotIn("SensitivePaste.forget()", lock)
        leave = view.split("func dismountOnLeave()")[1].split("\n    }\n")[0]
        self.assertNotIn("SensitivePaste.forget", leave)
        self.assertIn("dismountOnLeave()", view)
        self.assertIn("Create form kept", view)
        self.assertIn("generatePassword(length: Int32 = 64)", read("ports/ios/VCPort/VcMobileBridge.swift"))
        self.assertIn("VC_ENTROPY_NEED = 8192", read("ports/shared/vc_mobile.cpp"))
        self.assertIn('portTag("copy_once")', view)
        self.assertIn('passwordTag: "create_password"', view)

    def test_volume_tools_on_android_and_ios(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        native = read("ports/android/app/src/main/java/dev/shivampingale/vcport/NativeBridge.kt")
        header = read("ports/shared/vc_mobile.h")
        for blob in (main, view):
            self.assertIn("Change volume password", blob)
            self.assertIn("Backup volume header", blob)
            self.assertIn("Restore volume header", blob)
            self.assertIn("Wipe cached passwords", blob)
            self.assertIn("USB/OTG", blob)
            self.assertIn("Keyfile generator", blob)
            self.assertIn("Volume properties", blob)
            self.assertIn("Set header key derivation algorithm", blob)
            self.assertIn("Remove all keyfiles from volume", blob)
        self.assertIn("nextPim", main)
        self.assertIn("nextPim", view)
        self.assertNotIn("Root / jailbreak", main)
        self.assertNotIn("Root / jailbreak", view)
        self.assertIn("changeHeader", native)
        self.assertIn("vc_change_header", header)
        self.assertIn("vc_backup_headers", header)
        self.assertIn("vc_generate_keyfile", header)

    def test_copy_move_device_files_on_android_and_ios(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        native = read("ports/android/app/src/main/java/dev/shivampingale/vcport/NativeBridge.kt")
        header = read("ports/shared/vc_mobile.h")
        for blob in (main, view):
            self.assertIn("Copy from device", blob)
            self.assertIn("Copy to device", blob)
            self.assertIn("Move to device", blob)
            self.assertIn("Move from device", blob)
            self.assertIn("Copy to volume", blob)
            self.assertIn("Move to volume", blob)
            self.assertIn("Could not delete the original", blob)
        self.assertIn("OpenMultipleDocuments", main)
        self.assertIn("OpenDocumentTree", main)
        self.assertIn("exportManyToDevice", main)
        self.assertIn("copyUriForNativeImport", main)
        self.assertIn("allowsMultipleSelection: true", view.split("isPresented: $copyFromDevicePresented")[1].split(".alert")[0])
        self.assertIn("exportCopy(urls:", view)
        self.assertIn("Tap one or more files in the volume, then Copy to device.", main)
        self.assertIn("Tap one or more files in the volume, then Copy to device.", view)
        imp = main.split("private fun importFromDevice")[1].split("private fun exportToDevice")[0]
        basket = main.split("private fun importUriIntoVolume")[1].split("private fun copyStreamProgress")[0]
        self.assertNotIn("/proc/self/fd", imp)
        self.assertNotIn("/proc/self/fd", basket)
        self.assertIn("KeyfileIo.wipe", imp)
        self.assertIn("KeyfileIo.wipe", basket)
        self.assertIn("importFile", native)
        self.assertIn("deleteFile", native)
        self.assertIn("vc_import_file", header)
        self.assertIn("vc_delete_file", header)

    def test_create_basket_on_android_and_ios(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        for blob in (main, view):
            self.assertIn("Add files to basket", blob)
            self.assertIn("Empty basket", blob)
            self.assertIn("from the basket into the volume", blob)
            self.assertIn("BASKET.sha256", blob)
            self.assertIn("Inside the volume", blob)
            self.assertIn("exFAT", blob)
            self.assertIn("Volume password", blob)

    def test_desktop_file_ops_on_android_and_ios(self) -> None:
        main = read_android_ui()
        view = read_ios_ui()
        native = read("ports/android/app/src/main/java/dev/shivampingale/vcport/NativeBridge.kt")
        header = read("ports/shared/vc_mobile.h")
        for blob in (main, view):
            self.assertIn("New folder", blob)
            self.assertIn("Rename", blob)
            self.assertIn("Wipe free space", blob)
            self.assertIn("Restore from embedded backup header", blob)
            self.assertIn("TrueCrypt Mode", blob)
            self.assertIn("Read-only", blob)
            self.assertIn("Protect hidden volume against damage", blob)
            self.assertNotIn("Desktop leftovers", blob)
        self.assertIn("mkdir", native)
        self.assertIn("wipeFreeSpace", native)
        self.assertIn("vc_mkdir", header)
        self.assertIn("vc_rmdir", header)
        self.assertIn("vc_rename", header)
        self.assertIn("vc_wipe_free_space", header)
        self.assertIn("read_only", header)
        self.assertIn("protect_hidden", header)
        self.assertIn("vc_protection_triggered", header)
        wipe_android = main[main.find("fun wipeFreeSpace") : main.find("fun restoreEmbeddedHeader")]
        self.assertIn("protectionTriggered", wipe_android)
        wipe_ios = view[view.find("func wipeFreeSpace") : view.find("func formatFatStamp")]
        self.assertIn("protectionTriggered", wipe_ios)

    def test_work_is_visual_on_android_and_ios(self) -> None:
        main = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        theme = read("ports/android/app/src/main/java/dev/shivampingale/vcport/VcPortTheme.kt")
        view = read("ports/ios/VCPort/ContentView.swift")
        native = read("ports/android/app/src/main/java/dev/shivampingale/vcport/NativeBridge.kt")
        header = read("ports/shared/vc_mobile.h")
        self.assertIn("WorkOverlay", theme)
        self.assertIn("WorkOverlay", main)
        self.assertIn("WorkOverlay", view)
        self.assertIn("progressPercent", native)
        self.assertIn("vc_progress_percent", header)
        self.assertIn("beginWork", main)
        self.assertIn("beginWork", view)

    def test_disguise_filenames_on_android_and_ios(self) -> None:
        main = read_android_ui()
        helper = read("ports/android/app/src/main/java/dev/shivampingale/vcport/ShareHelper.kt")
        view = read_ios_ui()
        for blob in (main, helper, view):
            self.assertIn("photo.jpg", blob)
            self.assertIn("model.safetensors", blob)
            self.assertIn("adapter.lora", blob)
        self.assertIn("Opening ignores the extension", main)
        self.assertIn("Opening ignores the extension", view)
        self.assertIn("File name (any extension)", main)
        self.assertIn("The name is only a disguise", main)
        self.assertIn("The name is only a disguise", view)
        self.assertIn("pimState", main)
        self.assertIn('pimState.value = "0"', main)
        self.assertIn("sanitizeDisguiseName", helper)

    def test_cmake_cpu_slices_are_explicit(self) -> None:
        cmake = read("ports/shared/upstream-sources.cmake")
        self.assertIn("ANDROID_ABI", cmake)
        self.assertIn("opt_avx2.c", cmake)
        self.assertIn("opt_sse2.c", cmake)
        self.assertIn("Aes_hw_armv8.c", cmake)
        self.assertIn("-O3 -march=armv8-a+crypto", cmake)
        self.assertIn("-mbranch-protection=standard", cmake)
        lists = read("ports/shared/CMakeLists.txt")
        self.assertIn("CRYPTOPP_DISABLE_AESNI", lists)
        self.assertIn("CRYPTOPP_DISABLE_SHANI", lists)
        self.assertIn("TC_IOS", lists)
        self.assertIn('CMAKE_SYSTEM_NAME STREQUAL "iOS"', lists)
        self.assertIn("vc_progress.cpp", lists)
        self.assertIn("vc_exfat.cpp", lists)
        self.assertIn("vc_crypto_safety_test", lists)
        self.assertIn("VC_ENABLE_ASAN", lists)
        self.assertIn("armv8-a+crypto", lists)
        self.assertIn("mfpu=neon", lists)
        self.assertIn("-ftree-vectorize", lists)
        self.assertIn("DetectArmFeatures", read("ports/shared/vc_mobile.cpp"))
        self.assertIn("Aescrypt.c", lists)
        wrap = read("ports/shared/run_wrap_test.sh")
        self.assertIn("vc_progress.cpp", wrap)
        self.assertIn("arm64|aarch64", wrap)
        self.assertIn("x86_64|amd64", wrap)
        self.assertIn("i686|i386", wrap)
        self.assertIn("CRYPTOPP_DISABLE_SHANI", wrap)
        self.assertIn("CRYPTOPP_DISABLE_AESNI", wrap)
        self.assertIn("-fstack-protector-strong", wrap)
        self.assertIn("-fno-common", wrap)
        self.assertIn("-mbranch-protection=standard", wrap)
        self.assertIn("overlay.cmake", lists)
        self.assertIn("Common/Token.cpp", cmake)
        self.assertNotIn("token_stubs.cpp", lists)
        keyfile = read("src/Volume/Keyfile.cpp")
        self.assertNotIn("TC_PORT_NO_TOKEN", keyfile)
        self.assertIn("TC_PORT_NO_TOKEN", lists)
        ios = read("ports/ios/build-native.sh")
        self.assertIn("iphonesimulator", ios)
        self.assertIn("x86_64", ios)
        self.assertIn("--all", ios)
        self.assertIn("${SDK}-${ARCH}", ios)
        yml = read("ports/ios/project.yml")
        self.assertIn("IOS_SDK", yml)
        self.assertIn("TARGETED_DEVICE_FAMILY: \"1,2\"", yml)


class SharedNativeContractsTests(unittest.TestCase):

    def test_arm64_keeps_sha256_hardware_path(self) -> None:
        # CRYPTOPP_DISABLE_X86ASM -> CRYPTOPP_DISABLE_ASM compiles out Sha2.c's
        # ARMv8 SHA-256 path. v0.3.15 shipped that way on Android and iOS.
        lists = read("ports/shared/CMakeLists.txt")
        head = lists.split('include("${CMAKE_CURRENT_SOURCE_DIR}/upstream-sources.cmake")')[0]
        self.assertNotIn("-DCRYPTOPP_DISABLE_X86ASM", head)
        self.assertIn("if(NOT _vc_arm64)\n\tadd_definitions(-DCRYPTOPP_DISABLE_X86ASM)", lists)
        mobile = read("ports/shared/vc_mobile.cpp")
        self.assertIn("#if CRYPTOPP_BOOL_ARMV8 && defined (CRYPTOPP_DISABLE_ASM)\n#error", mobile)
        self.assertIn("sha256_armv8.c", read("ports/shared/upstream-sources.cmake"))
        check = read("ports/scripts/check-arm-accel.sh")
        self.assertIn("sha256h", check)
        ci = read(".github/workflows/vcport.yml")
        self.assertIn("check-arm-accel.sh --apk", ci)
        self.assertIn("check-arm-accel.sh --ipa", ci)
    def test_wrap_kdf_is_32mib_argon2id(self) -> None:
        wrap = read("ports/shared/vc_wrap.cpp")
        self.assertIn("arc4random_buf", wrap)
        self.assertNotIn("sys/random.h", wrap)
        self.assertIn("const uint32_t kMemKib = 32768", wrap)
        header = read("ports/shared/vc_mobile.h")
        self.assertIn("vc_list_dir", header)
        self.assertIn("vc_list_dir_from", header)
        self.assertIn("VC_LIST_UI_MAX", header)
        self.assertIn("vc_change_header", header)
        self.assertIn("vc_backup_headers", header)
        self.assertIn("vc_restore_headers", header)
        mobile = read("ports/shared/vc_mobile.cpp")
        self.assertIn("fat_find_path", mobile)
        self.assertIn("EXFAT   ", mobile)
        # Output goes to a private temp file (mkstemp + 0600), renamed into
        # place only after every byte is written (and, on unwrap, re-MACed).
        self.assertIn("open_partial_next_to", wrap)
        self.assertIn("fchmod (fd, 0600)", wrap)
        self.assertIn("rename (s.partial", wrap)
        self.assertIn("mlock", wrap)
        self.assertIn("sanitize_name", wrap)

    def test_cmake_does_not_compile_windows_blake2s_ref(self) -> None:
        cmake = read("ports/shared/upstream-sources.cmake")
        self.assertNotIn("blake2s-ref.c", cmake)
        self.assertIn("blake2s.c", cmake)
        self.assertIn("jitterentropy-base.c", cmake)
        self.assertIn('COMPILE_FLAGS "-O0"', cmake)
        self.assertIn("opt_sse2.c", cmake)
        self.assertIn("opt_avx2.c", cmake)

    def test_cmake_listed_files_exist(self) -> None:
        if not FULL_TREE:
            self.skipTest("src/ lives in Veracrypt_port")
        cmake = read("ports/shared/upstream-sources.cmake")
        missing = []
        for rel in re.findall(r"\$\{VC_SRC\}/([A-Za-z0-9_./-]+\.(?:cpp|c))\b", cmake):
            path = ROOT / "src" / rel
            if not path.is_file():
                missing.append(rel)
        self.assertEqual(missing, [])

    def test_jni_does_not_log_passwords(self) -> None:
        jni = read("ports/shared/android_jni.cpp")
        self.assertNotIn("__android_log_print", jni)
        self.assertIn("vc_secure_wipe", jni)
        self.assertIn("listDir", jni)
        self.assertIn("vc_list_dir_from", jni)
        self.assertIn("VC_LIST_UI_MAX", jni)
        self.assertIn("!truncated!", jni)


class OverlayInventoryTests(unittest.TestCase):
    def _list(self, rel: str) -> list[str]:
        lines = []
        for line in read(rel).splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                lines.append(line)
        return lines

    def test_owned_and_patched_disjoint(self) -> None:
        owned = set(self._list("ports/overlay/owned.txt"))
        patched = set(self._list("ports/overlay/patched.txt"))
        replace = set(self._list("ports/overlay/replace.txt"))
        self.assertTrue(owned)
        self.assertFalse(patched)
        self.assertIn("Platform/Unix/File.cpp", replace)
        self.assertIn("Common/Token.cpp", replace)
        self.assertIn("Common/SecurityToken.h", replace)
        self.assertIn("Common/EMVToken.h", replace)
        self.assertFalse(owned & patched)

    def test_replace_files_exist(self) -> None:
        if not FULL_TREE:
            self.skipTest("overlay src/ lives in Veracrypt_port")
        for rel in self._list("ports/overlay/replace.txt"):
            self.assertTrue((ROOT / "ports/overlay/src" / rel).is_file(), rel)
            self.assertTrue((ROOT / "src" / rel).is_file(), rel)

    def test_patched_files_exist(self) -> None:
        if not FULL_TREE:
            self.skipTest("patched src/ files live in Veracrypt_port")
        for rel in self._list("ports/overlay/patched.txt"):
            self.assertTrue((ROOT / rel).is_file(), rel)

    def test_owned_port_files_exist(self) -> None:
        if not FULL_TREE:
            self.skipTest("owned overlay files live in Veracrypt_port")
        for rel in self._list("ports/overlay/owned.txt"):
            self.assertTrue((ROOT / rel).is_file(), rel)


class FreezeArchitectureTests(unittest.TestCase):
    """0.3.12 freeze: one tree, named cache errors, one closer, one Open suite."""

    def test_verify_build_script_is_the_reviewer_path(self) -> None:
        script = read("ports/scripts/verify-build.sh")
        self.assertIn("sha256", script.lower())
        self.assertIn("build-phones.sh", script)
        self.assertIn("debug-signed", script)
        self.assertIn("version.json", script)
        self.assertIn("--rebuild", script)
        self.assertIn("--hash-only", script)
        self.assertTrue(resolve("ports/scripts/verify-build.sh").is_file())

    def test_cache_copy_names_need_and_free(self) -> None:
        android = read_android_ui()
        ios = read_ios_ui()
        for blob in (android, ios):
            self.assertIn("Not enough free space in app storage. Needs", blob)
            self.assertIn("this phone has", blob)
            self.assertIn("Could not copy the container into app storage", blob)
        self.assertNotIn(
            "Not enough free space, or the Files picker could not be read",
            android,
        )

    def test_one_open_suite_and_one_session_closer(self) -> None:
        android = read_android_ui()
        ios = read_ios_ui()
        self.assertIn("BindOpenVolumeForm", android)
        self.assertIn("openVolumeForm(mountedSlot:", ios)
        self.assertIn('closeOpenVolumes("Wipe cached passwords complete. Volume closed.")', android)
        self.assertIn('closeOpenVolumes("Wipe cached passwords complete. Volume closed.")', ios)
        self.assertIn('closeOpenVolumes("Idle timeout. Volume closed.")', android)
        self.assertIn('closeOpenVolumes("Idle timeout. Volume closed.")', ios)
        self.assertIn('closeOpenVolumes("Screen locked. Volume closed.")', android)
        self.assertIn('closeOpenVolumes("Screen locked. Volume closed.")', ios)
        self.assertIn("Do not grow a fifth path", android)
        self.assertIn("Do not grow a fifth path", ios)
        onstop = android.split("override fun onStop()")[1].split("internal fun closeMountedVolume()")[0]
        self.assertIn("dismountOnLeave()", onstop)
        self.assertNotIn("closeOpenVolumes", onstop)
        self.assertIn("WorkOverlay", android)
        self.assertIn("WorkOverlay", ios)
        self.assertIn("fun VaultPane", android)
        self.assertIn("CreateVolumePane", android)
        self.assertIn("ToolsPane", android)
        self.assertIn("extension ContentView", read("ports/ios/VCPort/ContentView+Open.swift"))
        self.assertIn("extension ContentView", read("ports/ios/VCPort/ContentView+Mounted.swift"))
        self.assertIn("extension ContentView", read("ports/ios/VCPort/ContentView+Create.swift"))
        self.assertIn("extension ContentView", read("ports/ios/VCPort/ContentView+Tools.swift"))

    def test_master_is_the_freeze_tree(self) -> None:
        backlog = read("ports/docs/FEATURE-BACKLOG.md")
        self.assertIn("INSPIRATION.md", backlog)
        self.assertTrue((ROOT / "ports/docs/INSPIRATION.md").is_file())
        upstream = read("ports/UPSTREAM.md")
        self.assertIn("one shipping branch", backlog.lower())
        self.assertIn("experimental-otg-master", backlog.lower())
        self.assertIn("ignore", backlog.lower())
        self.assertIn("master", upstream.lower())

    def test_same_keyfile_is_not_added_twice_in_a_session(self) -> None:
        android = read_android_ui()
        ios = read_ios_ui()
        for blob in (android, ios):
            self.assertIn("Already in this session", blob)
            self.assertIn("same file twice is a different mix", blob)
        keys = read("ports/android/app/src/main/java/dev/shivampingale/vcport/UnlockFactors.kt")
        self.assertIn("fun existingCopy", keys)
        self.assertIn("fun readFileBytes", keys)
        gen = read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt")
        gen = gen.split("internal fun generateSessionKeyfiles")[1].split("internal fun offerGenerated")[0]
        self.assertNotIn("uniqueNamed", gen)
        self.assertIn("readFileBytes", read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt"))
        self.assertIn("pendingCreatedPathState", read("ports/android/app/src/main/java/dev/shivampingale/vcport/MainActivity.kt"))
        self.assertIn("alreadyHasKeyfile", ios)


if __name__ == "__main__":
    unittest.main(verbosity=2)
