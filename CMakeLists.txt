cmake_minimum_required(VERSION 3.18)
project(ember_red_portable C)

set(CMAKE_C_STANDARD 11)
set(MGBA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/mgba")

# Closed-source release hardening for custom companion & JNI targets
set(RELEASE_C_FLAGS -O3 -fPIC -fvisibility=hidden -Wno-unused-parameter -Wno-sign-compare)
set(RELEASE_LD_FLAGS -Wl,--strip-all)

add_library(main SHARED
    jni/main_android.c
    jni/audio_music.c
    jni/firered_companion.c
)

target_include_directories(main PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/jni"
    "${CMAKE_CURRENT_SOURCE_DIR}/../android_app/mgba_config"
    "${MGBA_DIR}/include"
    "${MGBA_DIR}/src"
)

target_compile_definitions(main PRIVATE
    M_CORE_GBA=1
    MINIMAL_CORE=1
    DISABLE_THREADING=1
    ENABLE_VFS=1
    ENABLE_VFS_FILE=1
    HAVE_LOCALE=1
    HAVE_XLOCALE=1
    HAVE_LOCALTIME_R=1
    HAVE_STRDUP=1
    HAVE_STRLCPY=1
    HAVE_STRTOF_L=1
)

target_compile_options(main PRIVATE ${RELEASE_C_FLAGS})
target_link_options(main PRIVATE ${RELEASE_LD_FLAGS})

target_link_libraries(main
    android
    log
    m
    OpenSLES
    mediandk
    dl
    c
)
