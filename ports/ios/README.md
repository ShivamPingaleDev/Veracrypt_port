# VC Port for iOS

File roles: [docs/CODE-MAP.md](../docs/CODE-MAP.md).

## Install on your iPhone (simple)

We do not put this app on the App Store. **You** sign it with **your Apple ID**. We never see that ID.

1. On a computer, install [AltStore](https://altstore.io/) or [SideStore](https://sidestore.io/).
2. Download `VCPort-0.3.18-unsigned-preview.ipa` from the [GitHub Release](https://github.com/ShivamPingaleDev/Veracrypt_port/releases/tag/v0.3.18).
3. Open that IPA in AltStore or SideStore and sign in with **your Apple ID**.
4. On the iPhone: **Settings → General → VPN & Device Management** → tap your name → **Trust**.
5. Open **VC Port**.

A free Apple ID lasts 7 days. Open AltStore or SideStore again before it expires. A copy you sign will not work on someone else’s iPhone.

If you have a Mac: open this folder in Xcode, pick your Team (your Apple ID), plug in the iPhone, press Run.

---

SwiftUI client (`VCPort`) that talks to the shared VeraCrypt volume core in `shared/`.

The FOSS path is: build from source, then sideload with AltStore / SideStore, or submit to the App Store if you want. Details: [FOSS.md](../FOSS.md).

## Build from source

1. Point `VC_SRC` at a Veracrypt_port `src` tree, or clone it next to this repo as `veracrypt/`.
2. Install [XcodeGen](https://github.com/yonaskolb/XcodeGen) (`brew install xcodegen`).
3. From this directory:

```bash
./build-native.sh
xcodegen generate
open VCPort.xcodeproj
```

4. **Sign it yourself.** There is no Apple-signed VC Port from this project. Each Apple user signs **their own** copy with their Apple **Team ID** (10 characters):
   - iPad Simulator (no Apple ID): `./run_ipad_sim.sh`
   - Full app-interface session on that Simulator: `./run_ios_session_test.sh`
   - Unsigned IPA (CI / AltStore input): `./build-unsigned-ipa.sh`
   - Your iPad, signed with your Team ID: `VC_PORT_IOS_TEAM=YOUR10CHARID ./sideload-sign.sh` (or `./sideload-sign.sh YOUR10CHARID`), then drop the IPA on the iPad in Finder.
   - Android and iOS together: `../scripts/build-phones.sh`
   - Or sideload `VCPort-*-unsigned-preview.ipa` with **AltStore / SideStore**, which signs it with **your** Apple ID.
   - Trust the developer cert under Settings → General → VPN & Device Management.
   - A signature you create will not install on someone else’s phone. AltStore `downloadURL` stays empty until a signed IPA exists.
5. The target already includes `PrivacyInfo.xcprivacy`, Keychain entitlements, and `ITSAppUsesNonExemptEncryption=true`. Fingerprint / Face ID unlock is shelved. `experimental-biometrics` is **stale**.

`VCPortEnableUpdateCheck` in `Info.plist` is **false**. The app does not use the network. `experimental-biometrics` (which had live Check for updates) is **stale**.

## Memory tagging (iPhone 17 / A19 and later)

> **Warning: not tested on real hardware.** The developer has no iPhone or iPad with an A19 chip or later. The code is checked on a Pixel with Arm memory tagging and in emulation, and the iPhone build and its entitlements are checked, but nobody has run it on an iPhone that supports tagging. Please report what you see.

A copy you sign in Xcode (26.4 or later) asks for Apple Enhanced Security with hardware memory tagging in **soft mode**: a memory error writes a crash report and the app keeps running. Older iPhones ignore it. The unsigned IPA for AltStore / SideStore does **not** have it, because an unsigned build carries no entitlements.

If your Apple ID can't sign it, the two lines that turn it off are in `Signing.xcconfig`.

## AltStore / SideStore

`altstore/source.json` is a source stub. After you have a signed IPA, add a `versions` entry with `downloadURL`, `size`, `version`, `buildVersion`, and `sha256`, then host the JSON (GitHub raw works). Users add that URL as a source in AltStore.

## App Store (optional)

Not required for FOSS. If you submit:

- Privacy Nutrition Label: data not collected
- Complete Apple’s encryption export questions (volume AES is not the HTTPS exemption; you likely need an ERN)
- Review notes must include the public source URL (TrueCrypt license)
- Do not use the VeraCrypt name

## Features

Unlock with any combination of **text password**, **keyfiles**, and **PIM**. Mount options: backup header, read-only, TrueCrypt Mode, and hidden-volume protection. Fingerprint / Face ID unlock is shelved. `experimental-biometrics` is **stale**.

Tap **Share encrypted file** to send `.hc` / `.tc` / `.vera` as-is (no password). The password generator never writes history. Tap **Share decrypted** on selected files to extract them from an opened FAT folder and present the system share sheet. **Copy from device** / **Copy to device** (and Move) transfer one or several files through the system Files picker; Move from the device says so if the original cannot be deleted. Several containers can stay mounted in one session (up to 8); **Copy to volume** / **Move to volume** send selected files into another mounted container. **New folder**, **Rename**, **Delete**, **Properties**, and **Wipe free space** work inside the open FAT volume. **View in app** previews one decrypted file inside VC Port (image, text, PDF, audio, video); it does not open VLC or Files.app. USB on iPhone is a **file on the stick** via Files. See OTG Master. Whole-disk USB Open is Android-only.

There is **no** File Provider extension. Files.app cannot browse an unlocked volume the way Finder can after VeraCrypt mounts a drive letter. Listing stays in the VC Port in-app browser.

License: this derived work is not named VeraCrypt. See `License.txt` in the repository root.

Portions of this product are based in part on TrueCrypt, freely available at http://www.truecrypt.org/
