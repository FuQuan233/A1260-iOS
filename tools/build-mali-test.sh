#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/../../.." && pwd)"
CLANG="${A1260_CLANG_BIN:-/home/fuquan/buildtools/linux-x86/clang-r547379/bin}/clang"
LD64="${A1260_LD64:-$WORKSPACE/work/a1260-darwin-build/cctools-build/ld64/src/ld/ld}"
export LD_LIBRARY_PATH="${A1260_LD64_LIBS:-$WORKSPACE/work/a1260-darwin-build/deps/usr/lib/x86_64-linux-gnu:$WORKSPACE/work/a1260-darwin-build/deps/usr/lib}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

OUT_DIR="$WORKSPACE/work/a1260-tools"
STUB_DIR="$OUT_DIR/stubs"
mkdir -p "$OUT_DIR"

if [[ ! -f "$STUB_DIR/IOKit.dylib" ]]; then
    bash "$SCRIPT_DIR/build-ios-stubs.sh"
fi

"$CLANG" --target=armv7-apple-ios6.0 -marm -O2 -fno-stack-protector -Wall -Wextra \
    -c "$SCRIPT_DIR/mali_test.c" -o "$OUT_DIR/mali_test.o"

"$LD64" -arch armv7 -iphoneos_version_min 6.0 -Z -e _main \
    "$OUT_DIR/mali_test.o" \
    "$STUB_DIR/libSystem.B.dylib" \
    "$STUB_DIR/IOKit.dylib" \
    "$STUB_DIR/CoreFoundation.dylib" \
    "$STUB_DIR/IOSurface.dylib" \
    -o "$OUT_DIR/mali_test"

ls -lh "$OUT_DIR/mali_test"
sha256sum "$OUT_DIR/mali_test"
