<div align="center">
  <img src=".github/assets/ic_launcher_round.png" alt="Ember Red Portable Emblem" width="96" height="96" />
  <br /><br />
  <picture>
    <img src=".github/assets/banner.svg" alt="Ember Red Portable Banner" width="100%" />
  </picture>
  <br /><br />
  <p>
    <img src="https://img.shields.io/badge/Release-v1.0.0-D92318?style=flat-square" alt="Release v1.0.0" />
    <img src="https://img.shields.io/badge/Native-C11%20%2F%20JNI-2B5B84?style=flat-square" alt="C11 / JNI" />
    <img src="https://img.shields.io/badge/Media-OpenGL%20ES%20%2F%20OpenSL%20ES-3DDC84?style=flat-square" alt="OpenGL ES / OpenSL ES" />
    <img src="https://img.shields.io/badge/Security-R8%20Hardened-6F42C1?style=flat-square" alt="R8 Hardened" />
    <img src="https://img.shields.io/badge/Core-mGBA%200.11.0%20(MPL--2.0)-FF8C00?style=flat-square" alt="mGBA 0.11.0" />
    <img src="https://img.shields.io/badge/ROM%20Included-None%20(BYO%20Backup)-critical?style=flat-square" alt="No ROM" />
  </p>
</div>

---

## Overview

**Ember Red Portable** (`project.red.portable.app`) is an independent, portable Android `NativeActivity` GBA engine and live EWRAM companion frontend powered by **mGBA 0.11.0**. No copyrighted ROMs, BIOS images, or game assets are bundled—users load their own legally owned `BPRE` `.gba` backup via Android's Storage Access Framework (SAF).

---

## Screenshots & UI Showcase

<table>
  <tr>
    <td align="center" width="33%">
      <img src=".github/assets/hud_overview.jpg" alt="HUD Overview" width="100%" />
      <br />
      <sub><strong>In-Game HUD</strong> &mdash; Touch controls, Filters, Fast-Forward, Save, Cheats, Randomizer &amp; Nuzlocke</sub>
    </td>
    <td align="center" width="33%">
      <img src=".github/assets/dex_companion.jpg" alt="DEX EWRAM Companion" width="100%" />
      <br />
      <sub><strong>DEX Companion</strong> &mdash; Live Party IVs, EVs, Ability, Hidden Power, Held Item &amp; TM/HM moves</sub>
    </td>
    <td align="center" width="33%">
      <img src=".github/assets/settings_mixer.svg" alt="Button Settings and Mixer" width="100%" />
      <br />
      <sub><strong>Settings &amp; Audio</strong> &mdash; Opacity, Color, Scale, Haptics, Custom Music Folder &amp; Licenses</sub>
    </td>
  </tr>
</table>

---

## Feature Matrix

| Module | Capabilities |
| --- | --- |
| `DEX` **Companion** | Real-time EWRAM reader for Party IVs, EVs, Nature, Ability, Hidden Power, Held Item, TM/HMs, Battle Catch % &amp; Type Effectiveness, and Route Radar. |
| `REW` **Rewind &amp; Save** | 30-second circular save-state ring buffer (20 slots @ 1.5s), lifecycle auto-save recovery, screenshot slot previews, and SAF `.sav` Export / Import. |
| `RAND / NUZ` **Modes** | Seeded encounter &amp; evolution randomizer, static **Held Item Randomizer** (with checksum update), and automatic Nuzlocke faint removal. |
| `AUDIO` **BGM Mixer** | OpenSL ES + MediaCodec custom background music folder playback with seamless Bluetooth &amp; lifecycle resume handling. |
| `SECURITY` **Hardening** | R8 code shrinking/obfuscation (`proguard-rules.pro`), stripped `arm64-v8a` symbols (`-fvisibility=hidden -Wl,--strip-all`), and JNI cert SHA-256 check. |

---

## Project Structure

```text
android_portable_app/
├── .github/assets/      # README banner, icons & screens
├── app/build.gradle     # Gradle R8 & release config
├── assets/              # Cheats & open-source licenses
├── java/.../app/        # NativeActivity host & SAF UI
├── jni/
│   ├── main_android.c   # HUD, rewind, randomizer, tamper
│   ├── firered_companion.c  # Live EWRAM companion
│   └── audio_music.c    # OpenSL ES + MediaCodec mixer
├── res/                 # Adaptive & legacy app icons
├── AndroidManifest.xml
├── CMakeLists.txt
├── proguard-rules.pro
└── build_release.sh     # NDK + R8 + apksigner script
```

---

<details>
<summary><strong>Building Release APK</strong> (NDK + R8 + apksigner)</summary>

```bash
./build_release.sh
```

1. Compiles `main_android.c`, `audio_music.c`, `firered_companion.c`, and `mGBA 0.11.0` with `-O3 -fvisibility=hidden`.
2. Links `libmain.so` with `-Wl,--strip-all` (exporting only `ANativeActivity_onCreate` and the 4 `Java_project_red_portable_app_*` JNI entry points).
3. Runs **R8** (`--release --pg-conf proguard-rules.pro`) to shrink and obfuscate Java classes into `classes.dex`.
4. Packages and signs `EmberRed-v1.0-release.apk` using the external release keystore (`apksigner` v2 + v3).

</details>

<details>
<summary><strong>Native JNI Architecture</strong> (Memory &amp; Lifecycle)</summary>

- **Entry Point:** `FireRedPortableActivity` extends `android.app.NativeActivity` and loads `libmain.so`.
- **Tamper Guard:** `verify_apk_signature()` inspects `PackageManager` signing certificates via JNI at startup and compares the SHA-256 digest against the release keystore before spawning the emulator thread.
- **Render &amp; Input Loop:** `emu_thread_main()` drives `mCore` at 60 FPS, composites software HUD overlays (`ANativeWindow`), samples `EWRAM` (`0x02000000`) for companion telemetry, and handles SAF callbacks from Java.

</details>

---

## Open-Source Attributions & Disclaimer

- **mGBA (v0.11.0)** — Copyright &copy; 2013&ndash;2023 Jeffrey Pfau, licensed under the **Mozilla Public License Version 2.0 (MPL-2.0)** (`third_party/mgba`). Unmodified/modified mGBA core source is available upon request or via the project repository.
- **inih** — Copyright &copy; 2009 Ben Hoyt, licensed under the **New BSD 3-Clause License**.
- Full license texts are bundled in [`assets/OPEN_SOURCE_LICENSES.txt`](assets/OPEN_SOURCE_LICENSES.txt) and viewable in-app via **Settings &rarr; ABOUT / LICENSES**.

> **Disclaimer:** This is an unofficial, independent emulator frontend and companion tool. It is not affiliated with, endorsed by, or connected to Nintendo, Game Freak, or Creatures Inc. No copyrighted ROMs, BIOS files, or game assets are included.
