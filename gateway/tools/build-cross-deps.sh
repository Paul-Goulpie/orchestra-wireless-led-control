#!/usr/bin/env bash
# ============================================================
# build-cross-deps.sh — Build orchgateway dependencies for a
# cross target as static libraries, into a local prefix.
#
#   RF24 (SPIDEV driver), EtcPal + sACN, cJSON
#
# Result (default):  gateway/cross/aarch64-linux-gnu/{include,lib}
# Then build the gateway with:
#   make CROSS_PREFIX=aarch64-linux-gnu- CROSS_DEPS=cross/aarch64-linux-gnu
#
# Requirements (Debian/Ubuntu host):
#   sudo apt-get install gcc-aarch64-linux-gnu g++-aarch64-linux-gnu cmake git
#
# Environment overrides: TRIPLE, PREFIX, WORK, JOBS,
#   RF24_VERSION, SACN_VERSION, CJSON_VERSION
# ============================================================
set -euo pipefail

TRIPLE=${TRIPLE:-aarch64-linux-gnu}
GATEWAY_DIR=$(cd "$(dirname "$0")/.." && pwd)
PREFIX=${PREFIX:-$GATEWAY_DIR/cross/$TRIPLE}
WORK=${WORK:-$GATEWAY_DIR/cross/build-$TRIPLE}
JOBS=${JOBS:-$(nproc)}

RF24_VERSION=${RF24_VERSION:-v1.5.0}
SACN_VERSION=${SACN_VERSION:-v4.0.0.5}
CJSON_VERSION=${CJSON_VERSION:-v1.7.18}

CC=${TRIPLE}-gcc
CXX=${TRIPLE}-g++
AR=${TRIPLE}-ar

for tool in "$CC" "$CXX" "$AR" cmake git; do
    command -v "$tool" >/dev/null || { echo "ERROR: $tool not found" >&2; exit 1; }
done

mkdir -p "$WORK" "$PREFIX/include" "$PREFIX/lib"

# Shallow clone of a tag, reused on later runs
fetch() {  # <url> <tag> <dir>
    if [ ! -d "$WORK/$3" ]; then
        git clone --depth 1 --branch "$2" "$1" "$WORK/$3"
    fi
}

# CMake toolchain file for the target
TOOLCHAIN=$WORK/toolchain.cmake
cat > "$TOOLCHAIN" <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR ${TRIPLE%%-*})
set(CMAKE_C_COMPILER   $CC)
set(CMAKE_CXX_COMPILER $CXX)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
EOF

# ------------------------------------------------------------
# RF24 — its CMake only builds a shared library: compile the
# SPIDEV driver sources directly into a static archive.
# ------------------------------------------------------------
echo "==> RF24 $RF24_VERSION"
fetch https://github.com/nRF24/RF24.git "$RF24_VERSION" RF24
(
    cd "$WORK/RF24"
    cp utility/SPIDEV/includes.h utility/includes.h   # select SPIDEV driver
    rm -rf obj && mkdir obj
    for src in RF24.cpp utility/SPIDEV/*.cpp; do
        "$CXX" -O2 -std=c++14 -Wall -c "$src" -o "obj/$(basename "${src%.cpp}").o"
    done
    rm -f "$PREFIX/lib/librf24.a"
    "$AR" rcs "$PREFIX/lib/librf24.a" obj/*.o
    mkdir -p "$PREFIX/include/RF24/utility/SPIDEV"
    cp RF24.h nRF24L01.h RF24_config.h "$PREFIX/include/RF24/"
    cp utility/includes.h "$PREFIX/include/RF24/utility/"
    cp utility/SPIDEV/*.h "$PREFIX/include/RF24/utility/SPIDEV/"
)

# ------------------------------------------------------------
# sACN (pulls EtcPal through CPM) — static libraries
# ------------------------------------------------------------
echo "==> sACN $SACN_VERSION (+ EtcPal)"
fetch https://github.com/ETCLabs/sACN.git "$SACN_VERSION" sACN
cmake -S "$WORK/sACN" -B "$WORK/sACN/build" \
      -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$PREFIX" \
      -DSACN_BUILD_TESTS=OFF -DSACN_BUILD_EXAMPLES=OFF \
      -DSACN_BUILD_TEST_TOOLS=OFF -DSACN_INSTALL_PDBS=OFF
cmake --build "$WORK/sACN/build" -j "$JOBS"
cmake --install "$WORK/sACN/build"

# ------------------------------------------------------------
# cJSON — single source file, static archive
# ------------------------------------------------------------
echo "==> cJSON $CJSON_VERSION"
fetch https://github.com/DaveGamble/cJSON.git "$CJSON_VERSION" cJSON
(
    cd "$WORK/cJSON"
    "$CC" -O2 -std=c89 -Wall -c cJSON.c -o cJSON.o
    rm -f "$PREFIX/lib/libcjson.a"
    "$AR" rcs "$PREFIX/lib/libcjson.a" cJSON.o
    mkdir -p "$PREFIX/include/cjson"
    cp cJSON.h "$PREFIX/include/cjson/"
)

echo
echo "Dependencies installed in: $PREFIX"
ls -l "$PREFIX/lib"
