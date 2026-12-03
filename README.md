# Ember Red Portable (Android)

An independent, portable GBA engine and companion frontend for Android (`project.red.portable.app`) with no bundled ROMs, BIOS, or copyrighted game assets.

## Project Structure

- `java/project/red/portable/app/FireRedPortableActivity.java` — Android `NativeActivity` host, SAF ROM/save pickers, audio route listener, and license viewer.
- `jni/main_android.c` — Software HUD, touch controls, ring-buffer rewind, randomizer, Nuzlocke enforcement, and native signature tamper verification.
- `jni/firered_companion.c` / `.h` — Live EWRAM companion reader (Party IVs/EVs/Hidden Power/Abilities/Items/TM-HMs, Battle Catch/Effectiveness, Route Radar).
- `jni/audio_music.c` / `.h` — OpenSL ES + MediaCodec custom background music mixer.
- `assets/` — Cheat reference (`cheats.md`) and open-source attributions (`OPEN_SOURCE_LICENSES.txt`).
- `res/` — Adaptive and legacy `Ember Red` launcher icons.
- `proguard-rules.pro` / `CMakeLists.txt` / `app/build.gradle` / `build_release.sh` — Release hardening, R8 obfuscation, and native symbol stripping configuration.

## Building Release APK

```bash
./build_release.sh
```

The script compiles native C targets with `-O3 -fvisibility=hidden -Wl,--strip-all`, runs R8 (`--release --pg-conf proguard-rules.pro`) to shrink and obfuscate Java classes, packages `EmberRed-v1.0-release.apk`, and signs it with the external release keystore.

## Open-Source Attributions

- **mGBA (v0.11.0)** — Copyright © 2013–2023 Jeffrey Pfau, licensed under the **Mozilla Public License Version 2.0 (MPL-2.0)** (`third_party/mgba`). Unmodified/modified mGBA core source is available upon request or via the project repository.
- **inih** — Copyright © 2009 Ben Hoyt, licensed under the **New BSD 3-Clause License**.
