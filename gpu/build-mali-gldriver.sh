#!/usr/bin/env bash
set -euo pipefail

GPU_DIR="$(cd "$(dirname "$0")" && pwd)"
MESA_ROOT="/home/fuquan/Documents/Codex/2026-12-09/files-mentioned-by-the-user-a1260/work/a1260-mesa-build"
MESA="$MESA_ROOT/mesa-23.3.6"
BUILD="$MESA_ROOT/build-ios"
STUBS="$MESA_ROOT/ios613-stubs"
OUT_BUNDLE="$GPU_DIR/out/MT6580MaliGLDriver.bundle"
TMP_DIR="/tmp/mali-gldriver-build"

mkdir -p "$OUT_BUNDLE" "$TMP_DIR"

# 1. Regenerate GLI dispatch thunks from gli_dispatch_offsets.h + Mesa glapitable.h
python3 "$GPU_DIR/gen_gli_thunks.py"

# 2. Extract exact 122 _gld* export list so no internal Mesa symbols leak
grep -oE '^((const char \*)|(void )|(uint32_t ))gld[A-Za-z0-9_]+' "$GPU_DIR/MT6580MaliGLDriver.c" \
  | awk '{print "_" $NF}' | sort -u > "$TMP_DIR/exports.txt"
echo "[build] Exporting $(wc -l < "$TMP_DIR/exports.txt") _gld* symbols"

COMMON_CFLAGS=(
  -O2 -mfpu=neon -fPIC -fno-stack-protector
  -DHAVE_PTHREAD -DHAVE_STRUCT_TIMESPEC
  -I"$GPU_DIR"
  -I"$MESA/include"
  -I"$MESA/src"
  -I"$MESA/src/mapi"
  -I"$MESA/src/mesa"
  -I"$MESA/src/gallium/include"
  -I"$MESA/src/gallium/auxiliary"
  -I"$MESA/src/gallium/drivers/lima"
  -I"$MESA/src/gallium/winsys/lima/drm"
  -I"$MESA/src/panfrost/shared"
  -I"$BUILD/src"
  -I"$BUILD/src/mesa"
  -I"$BUILD/src/mapi/glapi/gen"
)

echo "[build] Compiling drm_xnu_shim.c ..."
"$MESA_ROOT/bin/ios-clang" "${COMMON_CFLAGS[@]}" -c "$GPU_DIR/drm_xnu_shim.c" -o "$TMP_DIR/drm_xnu_shim.o"

echo "[build] Compiling mesa_eagl_bridge.c ..."
"$MESA_ROOT/bin/ios-clang" "${COMMON_CFLAGS[@]}" -c "$GPU_DIR/mesa_eagl_bridge.c" -o "$TMP_DIR/mesa_eagl_bridge.o"

echo "[build] Compiling MT6580MaliGLDriver.c ..."
"$MESA_ROOT/bin/ios-clang" "${COMMON_CFLAGS[@]}" -c "$GPU_DIR/MT6580MaliGLDriver.c" -o "$TMP_DIR/MT6580MaliGLDriver.o"

echo "[build] Linking MT6580MaliGLDriver.bundle Mach-O bundle with Mesa 23.3.6 lima..."
"$MESA_ROOT/bin/ios-clang++" -O2 -fno-stack-protector -bundle \
  "$TMP_DIR/MT6580MaliGLDriver.o" \
  "$TMP_DIR/mesa_eagl_bridge.o" \
  "$TMP_DIR/drm_xnu_shim.o" \
  "$BUILD/src/gallium/winsys/lima/drm/liblimawinsys.a" \
  "$BUILD/src/gallium/drivers/lima/liblima.a" \
  "$BUILD/src/panfrost/shared/libpanfrost_shared.a" \
  "$BUILD/src/mesa/libmesa.a" \
  "$BUILD/src/gallium/auxiliary/libgallium.a" \
  "$BUILD/src/compiler/glsl/libglsl.a" \
  "$BUILD/src/compiler/glsl/libglsl_util.a" \
  "$BUILD/src/compiler/glsl/glcpp/libglcpp.a" \
  "$BUILD/src/compiler/nir/libnir.a" \
  "$BUILD/src/compiler/libcompiler.a" \
  "$BUILD/src/util/libmesa_util.a" \
  "$BUILD/src/util/libxmlconfig.a" \
  "$BUILD/src/util/blake3/libblake3.a" \
  "$BUILD/src/c11/impl/libmesa_util_c11.a" \
  "$BUILD/libglapi_static.a" \
  -Wl,-exported_symbols_list,"$TMP_DIR/exports.txt" \
  -Wl,-dead_strip \
  -Wl,-S \
  "$STUBS/IOKit.dylib" "$STUBS/CoreFoundation.dylib" "$STUBS/IOSurface.dylib" \
  -lz -lc++ -lc++abi -latomic -lSystem \
  -o "$OUT_BUNDLE/MT6580MaliGLDriver"

cp "$GPU_DIR/Info.plist" "$OUT_BUNDLE/Info.plist"

ls -lh "$OUT_BUNDLE/MT6580MaliGLDriver"
/home/fuquan/buildtools/linux-x86/clang-r547379/bin/llvm-objdump --macho --dylibs-used "$OUT_BUNDLE/MT6580MaliGLDriver"
echo "[build] Exported symbols check:"
/home/fuquan/buildtools/linux-x86/clang-r547379/bin/llvm-nm -g --defined-only "$OUT_BUNDLE/MT6580MaliGLDriver" | wc -l
