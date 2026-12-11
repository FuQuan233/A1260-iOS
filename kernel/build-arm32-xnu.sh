#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
workspace=$(cd "$script_dir/../../.." && pwd)
prepared="$workspace/work/a1260-xnu"
legacy="$workspace/work/a1260-darwin-build"
source_root="${A1260_XNU_SOURCE:-$prepared/hd2/xnu}"
tools="${A1260_XNU_TOOLS:-$prepared/tools/bin}"
clang_bin="${A1260_CLANG_BIN:-/home/fuquan/buildtools/linux-x86/clang-r547379/bin}"
ld64="${A1260_LD64:-$legacy/cctools-build/ld64/src/ld/ld}"
entry_check="${A1260_XNU_ENTRY_CHECK:-0}"
case "$entry_check" in
    0) default_build_dir="$prepared/build-armpba8" ;;
    1) default_build_dir="$prepared/build-a1260-entry" ;;
    2) default_build_dir="$prepared/build-a1260-mmu" ;;
    3) default_build_dir="$prepared/build-a1260-arm-init" ;;
    4) default_build_dir="$prepared/build-a1260-hardware" ;;
    5) default_build_dir="$prepared/build-a1260-irq" ;;
    6) default_build_dir="$prepared/build-a1260-cpu-irq" ;;
    7) default_build_dir="$prepared/build-a1260-platform-clock" ;;
    8) default_build_dir="$prepared/build-a1260-vm" ;;
    9) default_build_dir="$prepared/build-a1260-mach-vm" ;;
    10) default_build_dir="$prepared/build-a1260-scheduler" ;;
    11) default_build_dir="$prepared/build-a1260-timed-wait" ;;
    12) default_build_dir="$prepared/build-a1260-iokit" ;;
    13) default_build_dir="$prepared/build-a1260-bsd-root-aligned" ;;
    14) default_build_dir="$prepared/build-a1260-pid1" ;;
    *) printf 'A1260_XNU_ENTRY_CHECK must be between 0 and 14.\n' >&2; exit 1 ;;
esac
build_dir="${A1260_XNU_BUILD_DIR:-$default_build_dir}"
sdk="${A1260_XNU_SDK:-$prepared/sdk}"
jobs="${A1260_XNU_JOBS:-8}"
export LD_LIBRARY_PATH="${A1260_LD64_LIBS:-$legacy/deps/usr/lib/x86_64-linux-gnu:$legacy/deps/usr/lib}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PATH="$tools:$PATH"

if ! test -f "$source_root/Makefile"; then
    printf 'Set A1260_XNU_SOURCE to the patched HD2 xnu source directory.\n' >&2
    exit 1
fi
for name in mig migcom unifdef tcsh kextsymboltool setsegname strip nmedit; do
    if ! test -x "$tools/$name"; then
        printf 'Missing host tool %s in %s\n' "$name" "$tools" >&2
        exit 1
    fi
done
for path in "$clang_bin/clang" "$clang_bin/clang++" "$ld64"; do
    if ! test -x "$path"; then
        printf 'Missing target tool %s\n' "$path" >&2
        exit 1
    fi
done

mkdir -p "$build_dir/obj" "$build_dir/sym" "$build_dir/dst" "$sdk"
migcc="$build_dir/arm-clang"
printf '#!/usr/bin/env bash\nexec %q --target=armv7-apple-ios6.0 "$@"\n' \
    "$clang_bin/clang" > "$migcc"
chmod +x "$migcc"

arm_alignment=""
if (( entry_check >= 13 )); then
    arm_alignment="-mno-unaligned-access"
fi

opts=(
    "TARGET_CONFIGS=DEVELOPMENT ARM ARMPBA8" "ARCH_CONFIGS=ARM"
    "MACHINE_CONFIG=ARMPBA8" "KERNEL_CONFIGS=DEVELOPMENT"
    "OBJROOT=$build_dir/obj" "SYMROOT=$build_dir/sym" "DSTROOT=$build_dir/dst"
    "SDKROOT=$sdk" "SDKROOT_RESOLVED=$sdk" "SDKVERSION=6.1"
    "CC=$clang_bin/clang --target=armv7-apple-ios6.0"
    "CXX=$clang_bin/clang++ --target=armv7-apple-ios6.0"
    "HOST_CC=/usr/bin/clang -std=gnu89" "HOST_FLEX=/usr/bin/flex" "HOST_BISON=/usr/bin/bison"
    "XCRUN=/bin/false" "MIG=$tools/mig" "MIGCOM=$tools/migcom" "MIGCC=$migcc"
    "UNIFDEF=$tools/unifdef" "TAR=/usr/bin/tar"
    "KEXT_CREATE_SYMBOL_SET=$tools/kextsymboltool" "SEG_HACK=$tools/setsegname"
    "STRIP=$tools/strip" "NM=/usr/bin/llvm-nm-14" "LIPO=/usr/bin/llvm-lipo-14"
    "LIBTOOL=/usr/bin/llvm-libtool-darwin-14" "NMEDIT=$tools/nmedit"
    "DEPLOYMENT_TARGET_FLAGS=-miphoneos-version-min=6.0"
    "RC_LDFLAGS=-fuse-ld=$ld64 -Wl,-Z" "LD_KERNEL_LIBS="
    "OTHER_CFLAGS=-DA1260_ENTRY_CHECK=$entry_check $arm_alignment -Wno-error -Wno-ignored-optimization-argument -Wno-deprecated-non-prototype -Wno-int-conversion -Wno-implicit-function-declaration -Wno-incompatible-function-pointer-types"
    "OTHER_CXXFLAGS=-DA1260_ENTRY_CHECK=$entry_check $arm_alignment -std=gnu++98 -mllvm -disable-atexit-based-global-dtor-lowering -Wno-error -Wno-ignored-optimization-argument -Wno-register -Wno-c++11-narrowing"
    "NO_DTRACE_SYMS=YES" "BUILD_LTO=0" "MAKEJOBS=-j$jobs"
)
printf 'Building DEVELOPMENT ARM ARMPBA8 with A1260_ENTRY_CHECK=%s. Log: %s\n' "$entry_check" "$build_dir/build.log"
if ! make -C "$source_root" --output-sync=target "${opts[@]}" all > "$build_dir/build.log" 2>&1 ||
    rg -q '^make(\[[0-9]+\])?: \*\*\*' "$build_dir/build.log"; then
    rg -n -m 28 'error:|Permission denied|not found|Undefined symbols|\*\*\*' "$build_dir/build.log" >&2 || true
    exit 1
fi
output="$build_dir/obj/DEVELOPMENT_ARM_ARMPBA8"
test -s "$output/mach_kernel" && test -s "$output/mach_kernel.sys"
unresolved=$(llvm-nm-14 --undefined-only "$output/mach_kernel.sys")
if [[ -n "$unresolved" ]]; then
    printf 'Unexpected undefined symbols in the kernel.\n' >&2
    exit 1
fi
llvm-readobj-14 --file-headers "$output/mach_kernel"
sha256sum "$output/mach_kernel" "$output/mach_kernel.sys"
