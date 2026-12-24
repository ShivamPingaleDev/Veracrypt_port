# VC Port changelog

Release notes by version. The git commit list from Veracrypt_port is in [HISTORY.md](HISTORY.md).

## 0.3.18

Alpha. Same `applicationId` as 0.3.17, but each GitHub APK is signed with its own debug certificate, so it does not install over 0.3.17. Copy your containers out to Files first, then uninstall 0.3.17: uninstalling deletes what is kept inside the app. Not 1.0, not a store build.

- A container too big to copy into app storage now opens, read-only, straight from its own file. Tick Read-only before choosing one to skip the copy for any size. Nothing is written to the file, and its size and modified date stay as they were. If the file changes, is cut short or its drive is ejected while open, reads stop with an error. Saving to such a container is not supported yet, and header tools still need a full copy.
- Android closes such a container when its drive is ejected.
- A decrypted copy that fails part-way is zeroed and removed at once on both phones.
- Tests: `ports/scripts/test_report.py` runs them and saves every result and measurement as files.
- The Mounted tab shows the free space inside the open container, counted from its own FAT or exFAT bitmap.
- An NTFS or ext container is named as unsupported instead of looking like a damaged FAT folder.
- A FAT filesystem smaller than its container (after Volume Expander on a computer) is never written past its own last cluster.
- Android: links and shares from other apps can no longer make VC Port open its own private files.
- Android: native libraries load on phones with 16 KB memory pages.
- Full format uses every core for slow ciphers and one for AES, which was fastest on a Pixel 10a.
- iPhone: a copy signed in Xcode asks for Apple memory tagging in soft mode (iPhone 17 / A19 and later). **Not tested on real hardware: the developer has none.** The unsigned IPA does not have it.
- Android USB sticks: a failed flush is no longer reported as saved, a stick whose card was changed is closed before anything reaches the new card, writes a stick loses in a reset or power blip are written again, padding is not accepted as data, short glitches are retried, and a write-protected stick says so. Tested on simulated sticks only.
- iPhone: a save counts only when the drive confirms the flush, and the check after it no longer reads bytes the app itself had just left in memory.
- Fingerprint and face unlock are shelved. They were already off in every build; the code is removed and old saved keys are still erased.
- Tests: 48,000 random operations on simulated failing USB sticks, with the results saved. The Android unit tests now run on GitHub too.
- Tests: every cipher goes through every header change, and a header change is killed at each write step.
- Create: a nested (hidden) volume always uses full format. Quick format left a zero gap that showed where the hidden volume was (#43). The backup header gets its own salt, like desktop VeraCrypt.
- Header tools, renames, deletes, moves and saves report only what really happened (#41 #44 #55 #64 #80).
- GitHub Release ships `VCPort-0.3.18.apk` (production build), `VCPort-0.3.18-debug.apk`, and `VCPort-0.3.18-unsigned-preview.ipa`. APKs stay debug-signed previews until you set a release keystore.

## 0.3.17

Alpha. Same `applicationId` as 0.3.16; this install replaces the old one. Not 1.0, not a store build.

- Android: a phone file is imported only when the bytes read match the size Files reported, and Move deletes originals only after that check and after the container is saved back (#83, #71).
- After Create saves over a document, any slot still mounted from it is closed without write-back, so the old container can't overwrite the new one (#79). Create's wipe never touches a cache a mounted slot uses (#67).
- Switching slots points the container path, URI and label at that slot, so header tools change the container on screen (#68).
- FAT/exFAT lookups prefer an exact name match and refuse to guess between case twins or long names cut to the same prefix (#73).
- Panic closes every volume through the native close-all, cancelling a running copy or wipe first, on both phones.
- GitHub Release ships `VCPort-0.3.17.apk` (production build), `VCPort-0.3.17-debug.apk`, and `VCPort-0.3.17-unsigned-preview.ipa`. APKs stay debug-signed previews until you set a release keystore.

## 0.3.16

Alpha. Same `applicationId` as 0.3.15; this install replaces the old one. Not 1.0, not a store build.

- Android container save-back is crash-safe: it writes a copy beside the original and swaps it in, so a crash or a full disk no longer truncates the container.
- Panic, screen lock and idle close a volume safely while a copy is still running. Panic wipe is faster on both phones and drops picked files, grants and typed secrets.
- Long wrap names, Files provider IDs and emoji passwords are hardened (standard UTF-8 to match desktop VeraCrypt).
- FAT/exFAT: emoji file names are kept, exFAT folders can be created inside folders and grow past about 32 files, FAT short names stay unique past ~99, and several corruption bugs are fixed (#76 #69 #14 #57 #72). The written volumes pass macOS fsck_msdos and fsck_exfat.
- iOS stores accented names precomposed (NFC), and a wrong password no longer clears the selected container.
- arm64 Android and iOS use the ARMv8 SHA-256 instructions.
- GitHub Release ships `VCPort-0.3.16.apk` (production build), `VCPort-0.3.16-debug.apk`, and `VCPort-0.3.16-unsigned-preview.ipa`. APKs stay debug-signed previews until you set a release keystore.

- iOS: containers picked in Files, including files on a USB drive (FAT, exFAT, APFS), now save back to that file. Before, edits and password changes stayed in the app copy and were dropped at dismount (#11). Open in from another app copies in first (#42).
- iOS save-back: containers up to 512 MiB are written in full beside the original and swapped in. Bigger ones, and drives that only grant the picked file, get just the changed 1 MiB chunks written in place, headers last, flushed to the device and read back. A save refuses to write when the drive is unplugged or the file changed outside VC Port.
- iOS: a failed save keeps the slot open with a **Save again** banner; a second Dismount drops the changes (#5). Move from device deletes the originals only after the container is saved (#71).
- iOS: every Files grant is released on Remove, session reset, and Panic (#61). The pick is remembered in memory only, so an unplugged drive can be found again in the same session; nothing is written to disk.
- Android USB drives: whole-disk USB (raw/fully encrypted sticks and partitions) now handles drives of 2 TiB and more (READ CAPACITY/READ/WRITE 16), refuses odd block sizes and hostile partition tables, sends multi-sector commands, and flushes the stick's cache (SYNCHRONIZE CACHE) on save and close. Pulling the stick out, or losing its USB permission, closes the volumes on it, says so, and never remounts by itself. Panic closes USB connections and forgets the device names. (#6, #19, #56)
- Android containers on a USB drive, SD card or cloud picked through Files: a save no longer overwrites a file that was changed, replaced or re-keyed elsewhere since it was opened, and a save to a drive that was unplugged is kept. A card offers Save again, Save as copy, or Discard. Nothing about the source is stored on disk.

- This line has **no** fingerprint / Face ID extra. `experimental-biometrics` is **stale**. Live Check for updates is not here.

- [HISTORY.md](HISTORY.md) copies the Veracrypt_port git commit list so the VCPort phone tree has the same history as the full repo.

## 0.3.15

Stable alpha. Same `applicationId` as 0.3.14; this install replaces the old one. Not 1.0, not a store build.

- The production APK is the FOSS release build: phone ABIs only, not debuggable, no native debug symbols, and no Compose test manifest.
- The debug APK is a separate file. It keeps the emulator ABIs and the test manifest.
- GitHub Release ships `VCPort-0.3.15.apk` (production build), `VCPort-0.3.15-debug.apk`, and an unsigned iOS preview IPA (`VCPort-0.3.15-unsigned-preview.ipa`). GitHub APKs stay debug-signed previews until you set a release keystore.

## 0.3.14

Beta. Same `applicationId` as 0.3.13; this install replaces the old one. Not 1.0, not a store build.

- Crypto workers stay asleep until open, create, or header tools, then stop when nothing is open. Phones keep two workers.
- The release APK is `armeabi-v7a` and `arm64-v8a`, with the C++ runtime linked in. The debug build still includes the emulator ABIs.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.14.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.14-unsigned-preview.ipa`).

## 0.3.13

Proof of concept (stable alpha). Same `applicationId` as 0.3.12; this install replaces the old one. Not 1.0, not a store build.

- Copy and move run on one transfer queue, with the job list visible. Cancel waits for the current file.
- Android shows an unlocked volume in the Files app only when you tick Allow Files to browse.
- Open is refused when VeraCrypt's own self-test fails.
- Full format fills nested free space. A failed open or create closes the handle and does not leave a partial container.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.13.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.13-unsigned-preview.ipa`).

## 0.3.12

Stable alpha: session keyfile mix stays one copy; Create save wipes and does not leave the new file selected; mount save-back and session reset ship in the 0.3.12 rebuild. GitHub release is positioned as **proof of concept** (demo builds, not production).

- Same keyfile picked or generated twice in one session stays one mix member (no `keyfile-2.key`). VeraCrypt would otherwise treat the extra copy as a different mix.
- After Create save or full dismount, secrets, basket, and container selection are wiped with a visible session-reset banner; tab returns to Volume.
- Mounted volumes save back to the picked URI on dismount, ×, idle, and screen-lock; auto-save after import, mkdir, and transfer (warn only on failure).
- Create offers **Quick format** (default) or optional **Full format (slow)** for plausible deniability; nested hidden volume stays quick-only.
- GitHub Actions tag builds no longer fail checkout (`fetch-tags` + tag push).
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.12.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.12-unsigned-preview.ipa`). Same `applicationId` as 0.3.11; it replaces the old install. Still alpha (not 1.0, not a store build).

## 0.3.11

Stable alpha: freeze maintenance on **master** (not 1.0). Tools About stays text only — it does not open a browser.

- Named app-storage space errors; `verify-build.sh` (tag → APK/IPA SHA-256); Open/Mounted/Create/Tools split out of the two mega screens; one session closer (`closeOpenVolumes`).
- Android Create Copy once sets status before the clipboard (emulator clipboard must not freeze the click). UI walk keeps the AVD awake and restarts it if Gradle loses the device.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.11.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.11-unsigned-preview.ipa`). Same `applicationId` as 0.3.10; it replaces the old install. Still alpha (not 1.0, not a store build).

## 0.3.10

Stable alpha: tabs Volume → Create → Mounted → Tools; Empty Mounted slots open a scrollable Open popup; typed idle time on Open; compact Tools About.

- Mounted keeps the file list. Tap Empty (or Open another container) for the same Open suite as the Volume tab. Multiple slots still work.
- Idle dismount is a number + min/h on Open (0 = Off), not a Tools preset. Home and screen-lock still close volumes.
- Tools About is a short footer: first Hughes quote, contacts, Repo / Sponsor / Releases, TrueCrypt attribution.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.10.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.10-unsigned-preview.ipa`). Same `applicationId` as 0.3.9; it replaces the old install. Still alpha (not 1.0, not a store build).

## 0.3.9

Stable alpha: Android USB whole-disk Open without auto-mount, in-app preview, idle close, and the full Open-volume form on Mounted slots.

- Android can open a whole USB mass-storage disk (Scan USB disks). Nothing auto-mounts. Idea from [OTG Master](https://github.com/moylali/OTGMaster) by moylali. iPhone has no whole-disk USB Open.
- **View in app** previews a decrypted file inside VC Port (not VLC / Files).
- Idle / screen-lock close, panic quick-settings tile, PIM estimate, and SHA-256 in volume show WorkOverlay progress.
- Empty Mounted slots use the same Open path as the Volume tab (password, PIM, keyfiles, backup header, read-only, TrueCrypt Mode, hidden-volume protection).
- GitHub Actions: host Python contracts + parallel APK/IPA builds. wrap-test and host-macos are gone. Phone UI walks stay on a Mac.
- App stays **100% free**. Support links are on GitHub only.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.9.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.9-unsigned-preview.ipa`). Same `applicationId` as 0.3.8; it replaces the old install. Still alpha (not 1.0, not a store build).

## 0.3.8

Stable alpha: 2 MiB FAT volumes are FAT12, so files larger than one sector open in official desktop VeraCrypt.

- Phone Create (FAT) writes FAT12 when cluster count is under 4085, FAT16 otherwise. Open follows the same Microsoft rule, so a 32 KiB file is not truncated to 512 bytes on a computer.
- Desktop volumes with password, PIM, keyfile, AES-Twofish-Serpent, SHA-256, and a hidden volume open on Android and iOS. Phone-made FAT volumes open on desktop VeraCrypt 1.26.29.
- Sprint 10/11 gates: `ports/scripts/cross-phone-open.sh`, `ports/scripts/desktop-phone-open.sh`.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.8.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.8-unsigned-preview.ipa`). Same `applicationId` as 0.3.7; it replaces the old install. Still alpha (not 1.0, not a store build).

## 0.3.7

Stable alpha: shorter in-app About; several-file copy; Open after Home without `/proc/self/fd`.

- About keeps both Eric Hughes quotes, TrueCrypt attribution, GitHub URL, name, and email. Author footnote stays in the README, not the app.
- Copy from device / Move from device can pick several files. Copy to device / Move to device send every selected file (Android: a folder in Files when more than one is selected).
- Native open no longer uses `/proc/self/fd`. Payload import copies into cache first.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.7.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.7-unsigned-preview.ipa`). Same `applicationId` as 0.3.6; it replaces the old install. Still alpha (not 1.0, not a store build).

## 0.3.6

Stable alpha: Open a saved container after Home or closing the app.

- After Home or closing the app, Open copies the chosen container into app cache when the Files descriptor is gone, instead of failing with “Could not read the container file.”
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.6.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.6-unsigned-preview.ipa`). Same `applicationId` as 0.3.5; it replaces the old install. Still alpha (not 1.0, not a store build).

## 0.3.5

Phone release: wrap UI gone, Volume secrets wipe after Open, quieter Mounted tab.

- Drop wrap (`.vcpw`) from the Android and iOS apps. Copy files in and out of a volume instead.
- Tools no longer copies Volume PIM into New PIM. Home, save, and Dismount wipe Tools PIM with the other secrets.
- Mounted tab: one slim action row and a Folder menu instead of a stack of full-width buttons. Slot and file lists are quieter.
- After a successful Open, the Volume tab clears password, PIM, and mount-option checkboxes. Tools still uses the last unlock in RAM until Dismount.
- CI builds Android APKs and the unsigned iOS IPA in parallel (`.github/workflows/vcport.yml`). Local: `ports/scripts/build-phones.sh`. Sign the IPA with your Apple Team ID: `VC_PORT_IOS_TEAM=YOUR10CHARID ports/ios/sideload-sign.sh`.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.5.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.5-unsigned-preview.ipa`). Same `applicationId` as 0.3.4; it replaces the old install.

## 0.3.4

Phone release: session-test fixes on Android and iOS, full app-interface tests.

- Copy/move success is no longer overwritten by “Reading folder…”.
- Dismount clears backup-header / read-only / TrueCrypt / hidden-protect so the next open is not a wrong-password mix.
- Add/Remove keyfiles unlocks with the last successful keyfile mix, then writes the new list.
- App-interface session tests on the Android emulator and iPad Simulator: basket + nested volume, save wipes secrets, reopen, multi-mount copy/move, header backup/restore, KDF, keyfiles. Tests do not tap Panic wipe or Check for updates.
- Removed `archive/desktop/`. This repo is phone apps plus official VeraCrypt `src/`. On a computer, use official VeraCrypt.
- iPad Simulator run (`ports/ios/run_ipad_sim.sh`) and Xcode development sideload under your Apple ID (`ports/ios/sideload-sign.sh`).
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.4.apk`) and an unsigned iOS preview IPA (`VCPort-0.3.4-unsigned-preview.ipa`). Same `applicationId` as 0.3.3; it replaces the old install.

## 0.3.3

Phone release: save/open fix, wipe Create secrets after save, Mounted tab.

- After a volume is created and saved, password, PIM, and keyfiles are wiped. Open volume needs the password typed again.
- Saving a new volume no longer recopies the Files URI over the cache copy (that overwrite made Open fail with "Could not read the container file"). Picker copies go to unique names under cache `containers/`.
- Dedicated Mounted tab with a desktop-style slot column (8 slots). Volume/Create/Tools stay available while volumes are open. Select several files and Copy to volume / Move to volume across mounted containers.
- README explains how the phone apps work in plain steps and shows the current Volume, Create, Mounted, and Tools screens.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.3.apk`). Same `applicationId` as 0.3.2; it replaces the old install.

## 0.3.2

Phone release: official VeraCrypt `src/` with a thin overlay, one FOSS APK, Original and Dark mode.

- `src/` matches official VeraCrypt at the pin. Phone hunks use the same relative paths under `ports/overlay/src/` (`File.cpp`, `Token.cpp`, token headers). Official `Keyfile.cpp` is unchanged.
- This repo is phones plus original VeraCrypt `src/`. Mac/Linux GUI extras from this fork are frozen under `archive/desktop/` and are not built.
- GitHub Release ships **one** debug-signed FOSS APK (`VCPort-0.3.2.apk`). The Looks APKs (`styled` / `looksgithub`) are gone. The `github` flavor still builds and is also offline; it is not attached to the release.
- Appearance is Original (VeraCrypt-like) and Dark mode. Cyberpunk, Matrix, and MAGI live under `archive/looks/`.
- Several volumes can stay mounted in one session (up to 8). Copy to volume / Move to volume sends a file into the folder last opened on another mounted container. Toolbar Dismount still closes every volume and wipes secrets.
- Fingerprint / Face ID unlock and in-app Check for updates are not on master; they lived on `experimental-biometrics` (**now stale**). Production Android is the `foss` flavor (public source, no trackers, no INTERNET); there is no F-Droid store target.
- The app stays in Recents as a blank card (`FLAG_SECURE`). Home dismounts an open volume but keeps the Create wizard so Copy once still works.
- ARM64 AES uses the CPU crypto extension after `DetectArmFeatures()`. ARMv7 stays table AES with NEON. HMAC-SHA-512 is unchanged.

## 0.3.1

Phone release: hidden-volume write protection, full emulator NativeBridge + Compose UI tests, ARM crypto flags, and the XTS thread pool on open/create.

- Official VeraCrypt git + latest-release URLs in `ports/version.json`. Check for updates is a ≤20s HTTPS window to those hosts plus GitHub status; no redirects; the app never listens and never fetches `src/` or installs itself.
- Progress overlay on long jobs. Copy/move, New folder / Rename / Delete / Properties / Wipe free space, Read-only and TrueCrypt Mode, restore from the embedded backup header.
- Aligned FAT copy/wipe/export skip an extra sector buffer. Overlay polls at 10 Hz only while a job runs.
- Host tests: wrap/volume object cache, `test_quality.py` taxonomy + property/fuzz, fail-closed VCF2 decode. See `ports/tests/TESTING.md`.
- Fastlane changelog for versionCode 6; F-Droid recipe clones public `Veracrypt_port`; SECURITY.md and CI path filters match a public tree.
- FAT list cap 1024; `vc_list_dir_from` + Load more; iOS wrap uses `arc4random_buf`; iOS native defines `TC_IOS`.
- Nation-state APTs (Unit 8200, TAO, Lazarus, and the rest) are documented as out of scope: no key escrow, no intelligence backdoor, and no foolproof claim.
- Remember / biometric save stays off unless the user types REMEMBER. Password fields skip IME, Autofill, and iOS Keychain history. Desktop never writes History.xml; leftover history is overwritten then deleted.
- Host tests and pin scripts run in both Veracrypt_port (full tree) and the mobile-only VCPort repo.
- The mobile-only VCPort GitHub repo is public.
- About / README footnote: programming noob with a five-year IT engineering degree that did not work out; open to suggestions and advice.
- Generated passwords are 64 characters. Copy once works for wrap and new volumes. Finger-scribble entropy takes longer to fill.
- After Open volume, the FAT folder is shown in the app as Mounted in this app. Not a system drive.
- Work overlay names the live step and percent on a visible meter. Entropy scribble draws the finger path. Nothing runs out of sight.
- Dropped the unused Share tab and the duplicate USB/OTG picker button. Share encrypted stays on Volume and the bar in front of you.
- File-container VeraCrypt menu items are in the apps (create, open, dismount, password/KDF/keyfiles, header backup/restore, keyfile generator, benchmark, test vectors, properties, wipe cache, FAT folders, hidden-volume write protection). System encryption, devices, favorites, Quick Format, and the rest stay on a computer.
- About quotes Eric Hughes: we must defend our own privacy if we expect to have any.
- Android x86/x86_64 NDK slices link: software AES (no AES-NI asm), Argon2 AVX2 object on i686 so emulator ABIs package.
- iOS compiles on Xcode 26: listDir uses an Error wrapper; biometric keyfile byte count is not inlined in SwiftUI Text.
- Host lifecycle simulation: create a FAT volume with password, PIM, and a biometric keyfile, store files, dismount, reopen. Independent cases run on a CPU worker pool; HMAC-SHA-512 is unchanged. Phone-session + optional emulator NativeBridge test stay offline (no UpdateChecker).
- Android 64-bit openVolume handles: a live pointer may look negative as signed Long; JNI/UI use isOpen instead of handle > 0. Debug ARM cpu.c links with GNU89 inline so CPU_QueryAES/SHA2 exist at -O0.
- Emulator NativeBridge covers read-only, backup header, PIM 0, and hidden-volume write protection. Compose UI test walks Volume/Wrap/Create/Tools without tapping Panic wipe or Check for updates. ARM64 Debug NDK uses `-O2 -march=armv8-a+crypto`; armeabi-v7a uses NEON. `vc_runtime_start` warms the XTS thread pool after native load.
- Unsigned iOS IPA on GitHub Releases (`VCPort-0.3.1-unsigned-preview.ipa`). Re-sign with your Apple ID or sideload via AltStore. AltStore `downloadURL` stays empty.

## 0.3.0

Pre-public hardening cycle, then public relaunch.

- Host tests open a known-password FAT volume, list folders, and export nested files
- In-app FAT folder navigation on Android and iOS; exFAT stays unsupported
- Desktop Help → Check for updates honors StayOffline; panic wipe reports dismount failures
- `version.json` carries `android_apk_sha256` / `source_sha256` (empty until a hashed artifact exists)
- GitHub Release APK attach stays off; CI APKs are debug-signed previews only
- Contact emails and SECURITY.md

Not unbreakable. F-Droid screenshots are still missing.

## 0.2.2

Fix CI/NDK package builds: drop Windows-only `blake2s-ref.c`, link Argon2 SSE/AVX2 on x86_64.

## 0.2.1

High-threat hardening. Not unbreakable.

- Always-on screenshot block, recents hidden, no cloud/D2D backup
- Panic wipe and background session lock
- No exported DocumentsProvider; FileProvider no longer exposes all of cache
- System TLS CAs only; StrongBox when present
- Wrap: Argon2id 32 MiB, mode 0600, mlock keys
- Compelled-biometrics warning; FOSS profile in THREAT-MODEL.md

## 0.2.0

First tagged GitHub release.

- F-Droid flavor with no `INTERNET` permission; GitHub flavor with tap-to-check updates only
- Unlock mix: text password, PIM, keyfiles, and a biometric/device secret mixed as a VeraCrypt keyfile
- Privacy Manifest, encryption export flag, and AltStore source stub on iOS
- Fastlane metadata and an fdroiddata recipe
- Portable wrap/unwrap host test for CI

APKs from GitHub Actions are **debug-signed previews**. F-Droid (or your own keystore) must sign production builds.

## 0.1.0

Initial VC Port work on `master` (untagged): Apple silicon FUSE-T, Touch ID, native admin auth, Android/iOS clients, wrap helper.
