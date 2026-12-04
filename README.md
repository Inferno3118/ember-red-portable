<div align="center">
  <img src=".github/assets/ic_launcher_round.png" alt="Ember Red Portable Icon" width="96" height="96" />
  <br /><br />
  <picture>
    <img src=".github/assets/banner.svg" alt="Ember Red Portable Banner" width="100%" />
  </picture>
</div>

---

## Overview

**Ember Red Portable** (`project.red.portable.app`) is an Android `NativeActivity` frontend for **mGBA 0.11.0** with an integrated EWRAM overlay for Pokemon FireRed. It was built to keep everything needed for a FireRed playthrough in one lightweight app instead of juggling bloated multi-system emulators and external companion tools. No ROMs, BIOS images, or game assets are included; you supply your own `BPRE` `.gba` backup via Android's file picker.

[![Download APK](https://img.shields.io/badge/Download_APK-v1.0.0-D92318?style=for-the-badge&logo=android&logoColor=white)](https://github.com/Inferno3118/ember-red-portable/releases)

## Screenshots

<table>
  <tr>
    <td align="center" width="33%">
      <img src=".github/assets/hud_overview.jpg" alt="HUD Overview" width="100%" />
      <br />
      <sub><strong>In-Game HUD</strong>: Touch controls, filters, fast-forward, save, cheats, randomizer, and Nuzlocke toggle</sub>
    </td>
    <td align="center" width="33%">
      <img src=".github/assets/dex_companion.jpg" alt="DEX EWRAM Companion" width="100%" />
      <br />
      <sub><strong>DEX Overlay</strong>: Party IVs, EVs, ability, Hidden Power, held item, and TM/HM moves</sub>
    </td>
    <td align="center" width="33%">
      <img src=".github/assets/settings_mixer.svg" alt="Button Settings and Mixer" width="100%" />
      <br />
      <sub><strong>Settings &amp; Audio</strong>: Opacity, color, scale, haptics, custom music folder, and licenses</sub>
    </td>
  </tr>
</table>

## What It Does

- **Live FireRed party/catch-rate HUD (`DEX`)**: Reads party IVs, EVs, nature, ability, Hidden Power type/power, held item, and learned TM/HMs from EWRAM, plus active battle catch rates (Poke/Great/Ultra Ball), Gen 3 physical/special split, type effectiveness, and route encounter radar.
- **30-second rewind and recovery (`REW` / `SAVE`)**: Captures save-state snapshots every 1.5s (20 slots), writes an emergency recovery state with a thumbnail on pause/stop, and supports `.sav` export/import via Storage Access Framework.
- **Randomizer and Nuzlocke (`RAND` / `NUZ`)**: Seeded encounter and evolution randomizer, optional static held-item assignment for caught and battled Pokemon, and automatic faint removal.
- **Custom BGM folder playback**: OpenSL ES and MediaCodec mixer for playing your own audio tracks alongside or over game audio, with Bluetooth route resume handling.
- **Controls and display**: Resizable, draggable touch buttons with haptics, turbo toggle (`TRB`), screen filters, and automatic USB/Bluetooth gamepad mapping.

## Known Limitations

- EWRAM and ROM offsets target **Pokemon FireRed US v1.0 (`BPRE`)**. LeafGreen, other regions, or heavily modified ROM hacks may show inaccurate party, battle, or radar data.
- Custom BGM latency and resume timing vary depending on the device's Bluetooth audio buffer.

## Building

Requires Android NDK (`aarch64-linux-android-clang`), `javac`, `d8`/`R8`, `apksigner`, and an external release keystore configured via `EMBER_RELEASE_KS` and `EMBER_KS_PASS` (or edit `build_release.sh` defaults):

```bash
./build_release.sh
```

Outputs `EmberRed-v1.0-release.apk` in the project root.

## Open-Source Attributions & Disclaimer

- **mGBA (v0.11.0)**: Copyright (c) 2013-2023 Jeffrey Pfau, licensed under the **Mozilla Public License Version 2.0 (MPL-2.0)** (`third_party/mgba`). Unmodified and modified mGBA core source is available upon request or via the project repository.
- **inih**: Copyright (c) 2009 Ben Hoyt, licensed under the **New BSD 3-Clause License**.
- Full license texts are bundled in [`assets/OPEN_SOURCE_LICENSES.txt`](assets/OPEN_SOURCE_LICENSES.txt) and viewable in-app under **Settings -> ABOUT / LICENSES**.

This is an unofficial, independent emulator frontend and companion tool. It is not affiliated with or endorsed by Nintendo, Game Freak, or Creatures Inc.
