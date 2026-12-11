#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/../../.." && pwd)"
CLANG="${A1260_CLANG_BIN:-/home/fuquan/buildtools/linux-x86/clang-r547379/bin}/clang"
LD64="${A1260_LD64:-$WORKSPACE/work/a1260-darwin-build/cctools-build/ld64/src/ld/ld}"
export LD_LIBRARY_PATH="${A1260_LD64_LIBS:-$WORKSPACE/work/a1260-darwin-build/deps/usr/lib/x86_64-linux-gnu:$WORKSPACE/work/a1260-darwin-build/deps/usr/lib}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

OUT_DIR="$WORKSPACE/work/a1260-tools"
mkdir -p "$OUT_DIR"

"$CLANG" --target=armv7-apple-ios6.0 -marm -O2 -mno-unaligned-access \
    -fno-builtin -fno-stack-protector -ffreestanding -Wall -Wextra \
    -c "$SCRIPT_DIR/a1260sh.c" -o "$OUT_DIR/a1260sh.o"

"$LD64" -arch armv7 -iphoneos_version_min 6.0 -static -Z -e _start \
    "$OUT_DIR/a1260sh.o" -o "$OUT_DIR/a1260sh"

llvm-readobj-14 --file-headers "$OUT_DIR/a1260sh" | grep -E "Format|Arch|FileType|LoadCommands" || true
ls -lh "$OUT_DIR/a1260sh"
sha256sum "$OUT_DIR/a1260sh"
