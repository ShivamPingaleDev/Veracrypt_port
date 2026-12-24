#!/bin/sh
# #16: fail if a release APK or IPA still carries test controls.
# Test hooks live only in androidTest (Android) and #if DEBUG (iOS). This
# scans the exact artifact for their names, so a hook that slips back into
# main code, or a Release build with Debug settings, fails the job.
#   ports/scripts/check-release-test-hooks.sh --apk app-release.apk
#   ports/scripts/check-release-test-hooks.sh --ipa VCPort.ipa
#   ports/scripts/check-release-test-hooks.sh --self-test
set -eu

# Android: every MainActivity test hook by exact name (they now live in
# androidTest/.../MainActivityTestHooks.kt), plus that file's class. Exact
# names, not testing*, so library code in the DEX cannot false-positive.
# Keep in step with MainActivityTestHooks.kt (host test checks this).
APK_PATTERNS='MainActivityTestHooks|testingDeleteNamed|testingDeleteSelected|testingDirPath|testingGoToPath|testingSelectedNames|testingReceiveFile|testingRenameNamed|testingSelectContainerCopy|testingPick|testingWipeFreeSpace|testingAddBasketFiles|testingAddKeyfiles|testingClearKeyfiles|testingCopyHeaderBackup|testingCreateHiddenPassword|testingCreatePassword|testingEntryNames|testingExportNamed|testingFilesAppRootIds|testingFilesAppRootLabels|testingFinishCreateSave|testingFinishUsbPermission|testingFireIdleTimeout|testingGoParent|testingHashSelected|testingImportFiles|testingInjectFakeUsb|testingLastTransferReport|testingOpenDir|testingPimEstimate|testingPreviewUsbSelect|testingRestoreHeader|testingSelectContainer|testingSelectNames|testingSkipSystemPickers|testingSnapshotKeyfiles|testingStatus|testingTransferNamed|testingUnplugFakeUsb|testingVolumeInfo'
# iOS: the test-control class, its cold-start notification, the installer.
IPA_PATTERNS='VcPortTesting|vcPortTestingColdStart|testingColdStart|installTestingHooks'

scan() { # scan <label> <pattern> <file>...
	label="$1"; pat="$2"; shift 2
	found=0
	for f in "$@"; do
		hits=$(LC_ALL=C grep -aoE "$pat" "$f" | sort -u || true)
		if [ -n "$hits" ]; then
			echo "  FAIL $label: $(basename "$f") contains test hooks:"
			echo "$hits" | sed 's/^/    /' | head -40
			found=1
		fi
	done
	return $found
}

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM
case "${1:-}" in
	--apk)
		[ -f "${2:-}" ] || { echo "no such APK: ${2:-}" >&2; exit 2; }
		apk="$2"
		unzip -oq "$apk" 'classes*.dex' -d "$TMP"
		set -- "$TMP"/classes*.dex
		[ -f "$1" ] || { echo "  FAIL: no classes.dex in APK" >&2; exit 1; }
		if scan apk "$APK_PATTERNS" "$@"; then echo "OK  no test hooks in $(basename "$apk") ($# dex)"; else exit 1; fi
		;;
	--ipa)
		[ -f "${2:-}" ] || { echo "no such IPA: ${2:-}" >&2; exit 2; }
		unzip -oq "$2" 'Payload/*.app/*' -d "$TMP"
		bin=$(ls "$TMP"/Payload/*.app/VCPort 2>/dev/null | head -1)
		[ -n "$bin" ] || { echo "  FAIL: no VCPort binary in IPA" >&2; exit 1; }
		if scan ipa "$IPA_PATTERNS" "$bin"; then echo "OK  no test hooks in $(basename "$2")"; else exit 1; fi
		;;
	--self-test)
		# The scanner must catch planted names and pass clean input.
		printf 'xx\0testingInjectFakeUsb\0yy' > "$TMP/bad.dex"
		printf 'xx\0openVolume\0skipSystemPickersForTests\0yy' > "$TMP/good.dex"
		printf 'xx$s6VCPort13VcPortTestingC6sharedACvpZyy' > "$TMP/bad.bin"
		printf 'xx$s6VCPort12SystemSheetsO7skippedSbvpZyy' > "$TMP/good.bin"
		ok=1
		scan apk "$APK_PATTERNS" "$TMP/bad.dex" >/dev/null && { echo "self-test: missed planted APK hook"; ok=0; }
		scan apk "$APK_PATTERNS" "$TMP/good.dex" || { echo "self-test: false positive on clean dex"; ok=0; }
		scan ipa "$IPA_PATTERNS" "$TMP/bad.bin" >/dev/null && { echo "self-test: missed planted IPA hook"; ok=0; }
		scan ipa "$IPA_PATTERNS" "$TMP/good.bin" || { echo "self-test: false positive on clean binary"; ok=0; }
		[ $ok = 1 ] && echo "OK  self-test" || exit 1
		;;
	*) echo "usage: $0 --apk file | --ipa file | --self-test" >&2; exit 2 ;;
esac
