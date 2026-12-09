# GrapheneOS: memory tagging and hardened_malloc

Retrieved: 2026-12-09. grapheneos.org is blocked for direct download here,
so these are notes from a fetch tool plus the hardened_malloc README
(downloaded directly). Verify against the sources before relying on a
detail.

## Sources

- Features: https://grapheneos.org/features
- Usage (exploit protection compatibility mode): https://grapheneos.org/usage
- Releases: https://grapheneos.org/releases
- hardened_malloc README: https://github.com/GrapheneOS/hardened_malloc
- Forum, MTE for user-installed apps (release 2023112600 discussion):
  https://discuss.grapheneos.org/d/9151-grapheneos-version-2023112600-released
- Pixel 11 MTE status (Privacy Guides news, 2026-09-01):
  https://www.privacyguides.org/news/2026/09/01/pixel-11-has-hardware-mte-support-may-still-be-usable-for-grapheneos/

## What GrapheneOS does

- Features page: hardened_malloc uses "Hardware memory tagging for slab
  allocations (128k and below)"; the kernel uses "Basic hardware memory
  tagging ... in the main kernel memory allocators"; Vanadium has MTE on for
  its main allocator. Crash reporting "has special support for memory
  corruption caught by hardened_malloc and hardware memory tagging."
- Release 2023112600 (quoted on the forum): "you can now enable hardware
  memory tagging for all user installed apps on the Pixel 8 and Pixel 8
  Pro". Users then get a notification of the form "Memory tagging detected
  an error in APPNAME" (forum report, not an official page).
- Usage page, per-app "Exploit protection compatibility mode" (Settings >
  Apps > APP): it will "Disable memory tagging, unless the app has opted-in
  to it (only on compatible devices)" and "Switch from hardened_malloc to
  Android's standard allocator (Scudo)". So an app that sets
  `android:memtagMode` keeps MTE even when a user turns on compatibility
  mode for it.
- Features page: "too many user installed apps have latent memory
  corruption bugs and we need to provide the option to work around them."
- Recent releases list kernel driver bugs "caught by MTE" (2026-11), so MTE
  is on for the OS on supported Pixels.

## hardened_malloc and MTE (README)

- Random tags on every slab allocation, never the reserved 0 tag, never the
  slot's previous tag or its neighbours' tags, so linear overflows into the
  next slot are caught deterministically.
- Freed slots get tag 0, so use-after-free is caught deterministically until
  the slot is reused twice through both quarantines; untagged pointers can't
  reach slab memory.
- Slots are zeroed before reuse when tagging is on. Canaries and the
  write-after-free check are skipped when tagging is on.
- The README notes Android's MTE support is "very dynamic" (it can be turned
  off at runtime).

## What this means for an app developer

GrapheneOS publishes no separate developer guide. What follows from the
pages above:

1. Opt in with `android:memtagMode` so MTE stays on even if the user picks
   compatibility mode for the app.
2. Expect hardened_malloc, not Scudo, as the allocator on GrapheneOS. Its
   tag rules differ (deterministic neighbour and free-slot tags), so test on
   GrapheneOS as well as stock Android.
3. Treat every "Memory tagging detected an error" notification as a bug.

## Device support

- Pixel 8 and later (see the NDK list). Pixel 11: firmware passes
  `arm64.nomte` as of Android 17 QPR2 Beta 4; GrapheneOS reports minimal
  hardware support and is still testing (2026-09 report).
