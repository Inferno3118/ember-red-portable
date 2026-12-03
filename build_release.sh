#!/usr/bin/env bash
set -euo pipefail

PROJ="/data/user/0/ai.antigem/files/home/projects/fire red"
PORT="$PROJ/android_portable_app"
MGBA="$PROJ/third_party/mgba"
APP="$PROJ/android_app"
KS="${EMBER_RELEASE_KS:-$PROJ/ember_release.jks}"
KS_PASS="${EMBER_KS_PASS:-EmberRedRelease2026!}"

ANDROID_JAR="/data/user/0/ai.antigem/files/usr/var/lib/proot-distro/containers/ubuntu/rootfs/root/android-sdk/platforms/android-36/android.jar"
D8_JAR="/data/user/0/ai.antigem/files/usr/var/lib/proot-distro/containers/ubuntu/rootfs/root/android-sdk/build-tools/36.0.0/lib/d8.jar"

CC="aarch64-linux-android-clang"
CFLAGS=(
    -O3 -fPIC -std=c11 -fvisibility=hidden
    -I"$PORT/jni"
    -I"$APP/mgba_config"
    -I"$MGBA/include"
    -I"$MGBA/src"
    -DM_CORE_GBA=1
    -DMINIMAL_CORE=1
    -DDISABLE_THREADING=1
    -DENABLE_VFS=1
    -DENABLE_VFS_FILE=1
    -DHAVE_LOCALE=1
    -DHAVE_XLOCALE=1
    -DHAVE_LOCALTIME_R=1
    -DHAVE_STRDUP=1
    -DHAVE_STRLCPY=1
    -DHAVE_STRTOF_L=1
    -Wno-unused-parameter
    -Wno-sign-compare
)

mkdir -p "$PORT/build/classes" "$PORT/build/dex" "$PORT/apk_root/lib/arm64-v8a"

$CC "${CFLAGS[@]}" -c "$PORT/jni/main_android.c" -o "$PORT/build/main_android.o"
$CC "${CFLAGS[@]}" -c "$PORT/jni/audio_music.c" -o "$PORT/build/audio_music.o"
$CC "${CFLAGS[@]}" -c "$PORT/jni/firered_companion.c" -o "$PORT/build/firered_companion.o"

# Compile mGBA objects with hidden visibility too so only JNI + ANativeActivity_onCreate are exported
OBJ_REL="$PORT/build/mgba_obj_rel"
mkdir -p "$OBJ_REL"
for src in $(grep -oE '"\$(MGBA|APP)[^"]+\.c"' "$APP/build_mgba_core.sh" | tr -d '"'); do
    expanded="${src/\$MGBA/$MGBA}"
    expanded="${expanded/\$APP/$APP}"
    bname="$(basename "$expanded" .c)"
    dhash="$(printf '%s' "$expanded" | md5sum | cut -c1-8)"
    if [ ! -f "$OBJ_REL/${bname}_${dhash}.o" ] || [ "$expanded" -nt "$OBJ_REL/${bname}_${dhash}.o" ]; then
        $CC "${CFLAGS[@]}" -c "$expanded" -o "$OBJ_REL/${bname}_${dhash}.o"
    fi
done

$CC -shared -Wl,--strip-all -o "$PORT/apk_root/lib/arm64-v8a/libmain.so" \
    "$PORT/build/main_android.o" \
    "$PORT/build/audio_music.o" \
    "$PORT/build/firered_companion.o" \
    "$OBJ_REL"/*.o \
    -landroid -llog -lm -lOpenSLES -lmediandk -ldl -lc

rm -rf "$PORT/build/classes"/* "$PORT/build/dex"/*
javac --release 8 -cp "$ANDROID_JAR" -d "$PORT/build/classes" \
    "$PORT/java/project/red/portable/app/FireRedPortableActivity.java"

java -cp "$D8_JAR" com.android.tools.r8.R8 \
    --release --min-api 24 \
    --lib "$ANDROID_JAR" \
    --pg-conf "$PORT/proguard-rules.pro" \
    --output "$PORT/build/dex" \
    "$PORT/build/classes"/project/red/portable/app/*.class

python3 -c '
import os, zipfile

port = "/data/user/0/ai.antigem/files/home/projects/fire red/android_portable_app"
src_apk = os.path.join(port, "build", "unsigned.apk")
rel_apk = os.path.join(port, "build", "unsigned_release.apk")

replace_map = {
    "lib/arm64-v8a/libmain.so": os.path.join(port, "apk_root", "lib", "arm64-v8a", "libmain.so"),
    "classes.dex": os.path.join(port, "build", "dex", "classes.dex"),
    "assets/cheats.md": os.path.join(port, "assets", "cheats.md"),
    "assets/OPEN_SOURCE_LICENSES.txt": os.path.join(port, "assets", "OPEN_SOURCE_LICENSES.txt"),
}

with zipfile.ZipFile(src_apk, "r") as zin, zipfile.ZipFile(rel_apk, "w") as zout:
    for item in zin.infolist():
        if item.filename in replace_map:
            continue
        zout.writestr(item, zin.read(item.filename))
    for arcname, fpath in replace_map.items():
        zout.write(fpath, arcname, compress_type=zipfile.ZIP_DEFLATED)
'

apksigner sign --ks "$KS" --ks-pass "pass:$KS_PASS" --key-pass "pass:$KS_PASS" \
    --out "$PORT/EmberRed-v1.0-release.apk" "$PORT/build/unsigned_release.apk"

apksigner verify --verbose "$PORT/EmberRed-v1.0-release.apk"
