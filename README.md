<div align="center">
  <img src=".github/assets/ic_launcher_round.png" alt="Ember Red Portable Icon" width="128" height="128" />
  <h1>Ember Red Portable</h1>
  <p><strong>Independent, Portable GBA Engine &amp; Live Companion Frontend for Android</strong></p>
  <p>
    <img src="https://img.shields.io/badge/Platform-Android%20(arm64--v8a)-3DDC84?style=flat-square&logo=android&logoColor=white" alt="Platform" />
    <img src="https://img.shields.io/badge/Min%20SDK-24%20(Android%207.0)-blue?style=flat-square" alt="Min SDK" />
    <img src="https://img.shields.io/badge/Core-mGBA%200.11.0%20(MPL--2.0)-orange?style=flat-square" alt="Core" />
    <img src="https://img.shields.io/badge/ROM%20Included-None%20(BYO%20Backup)-critical?style=flat-square" alt="No ROM" />
  </p>
</div>

---

## Overview

**Ember Red Portable** (`project.red.portable.app`) is a standalone Android `NativeActivity` GBA emulator and companion frontend built around **mGBA 0.11.0**. No copyrighted ROMs, BIOS, or game assets are bundled—users supply their own legally owned `BPRE` `.gba` backup via Android's Storage Access Framework (SAF).

## Key Features

- **Live EWRAM Companion (`DEX`)**
  - **Party Inspector:** Real-time decryption of party IVs, EVs, Nature, Ability, Hidden Power Type/Base Power, Held Item, and learned TM/HM moves.
  - **Battle Calculator:** Live enemy stats, Poké/Great/Ultra Ball catch probability, Gen 3 Physical/Special split, and type effectiveness badges (`4x`–`0x`).
  - **Route Radar:** Current map wild encounter table with Pokédex caught status indicators.
- **30-Second Ring-Buffer Rewind (`REW`) & Auto-Save**
  - Circular native save-state buffer (20 slots @ 1.5s intervals) plus lifecycle emergency recovery and thumbnail slots.
- **Randomizer & Nuzlocke Modes (`RAND` / `NUZ`)**
  - Seeded encounter & evolution randomizer, optional **Held Item Randomizer** (assigns a static unique held item/berry per Pokémon), and automatic Nuzlocke faint removal.
- **Touch Ergonomics, Turbo & Controller Support**
  - Customizable button scale, opacity, color theme, layout drag-and-drop, haptics, `TRB` mode, and automatic physical gamepad mapping.
- **Custom Background Music & `.sav` Portability**
  - OpenSL ES + MediaCodec folder music mixer and SAF `EXPORT .SAV` / `IMPORT .SAV` for 128KB Flash saves.
- **Release Hardening**
  - R8 code shrinking/obfuscation (`proguard-rules.pro`), native symbol stripping (`-O3 -fvisibility=hidden -Wl,--strip-all`), and runtime signing-certificate SHA-256 tamper verification.

---

## Project Structure

```text
android_portable_app/
├── .github/assets/          # README icon showcase assets
├── app/build.gradle         # Gradle release config (R8 minify + shrinkResources)
├── assets/
│   ├── cheats.md            # Reference code list
│   └── OPEN_SOURCE_LICENSES.txt
├── java/project/red/portable/app/
│   └── FireRedPortableActivity.java
├── jni/
│   ├── main_android.c       # Software HUD, audio, randomizer, tamper check
│   ├── firered_companion.c  # Live EWRAM reader (party, battle, radar)
│   └── audio_music.c        # OpenSL ES + MediaCodec custom BGM mixer
├── res/                     # Adaptive vector & legacy density launcher icons
├── AndroidManifest.xml
├── CMakeLists.txt
├── proguard-rules.pro
└── build_release.sh         # Termux NDK + R8 + apksigner release script
```

---

## Building Release APK

```bash
./build_release.sh
```

Produces a stripped, R8-obfuscated, and release-signed `EmberRed-v1.0-release.apk`.

---

## Open-Source Attributions

- **mGBA (v0.11.0)** — Copyright © 2013–2023 Jeffrey Pfau, licensed under the **Mozilla Public License Version 2.0 (MPL-2.0)** (`third_party/mgba`). Unmodified/modified mGBA core source is available upon request or via the project repository.
- **inih** — Copyright © 2009 Ben Hoyt, licensed under the **New BSD 3-Clause License**.

See [`assets/OPEN_SOURCE_LICENSES.txt`](assets/OPEN_SOURCE_LICENSES.txt) (also accessible in-app via **Settings → ABOUT / LICENSES**).
