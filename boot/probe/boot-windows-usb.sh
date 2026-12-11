#!/usr/bin/env bash
# Build (pack) and boot an A1260 XNU boot.img on a Windows-USB-attached device
# (default: A12601A183202401) using Windows fastboot.exe and Windows adb server (port 5037).
#
# Usage:
#   bash outputs/A1260-iOS/boot/probe/boot-windows-usb.sh <tag> [--no-pack] [--serial SERIAL] [--base BASE_IMG] [--wait-sec N]
# Example:
#   bash outputs/A1260-iOS/boot/probe/boot-windows-usb.sh v84

set -euo pipefail

REPO_ROOT="/home/fuquan/Documents/Codex/2026-12-09/files-mentioned-by-the-user-a1260"
TAG="${1:?Usage: $0 <tag> [--no-pack] [--serial SERIAL] [--base BASE_IMG] [--wait-sec N]}"
shift || true

SERIAL="A12601A183202401"
BASE_IMG="$REPO_ROOT/work/a1260-windows-A12601A183202401/boot.img"
OUT_DIR="$REPO_ROOT/work/a1260-windows-A12601A183202401"
KERNEL="$REPO_ROOT/work/a1260-xnu/build-a1260-pid1/obj/DEVELOPMENT_ARM_ARMPBA8/mach_kernel"
DO_PACK=1
WAIT_SEC=420

while [[ $# -gt 0 ]]; do
  case "$1" in
    --no-pack) DO_PACK=0; shift ;;
    --serial) SERIAL="$2"; shift 2 ;;
    --base) BASE_IMG="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    --wait-sec) WAIT_SEC="$2"; shift 2 ;;
    *) echo "Unknown arg: $1" >&2; exit 2 ;;
  esac
done

unset ANDROID_ADB_SERVER_PORT
ADB="/usr/bin/adb"
FASTBOOT_EXE="/mnt/c/platform-tools/fastboot.exe"
WIN_STAGE_WSL="/mnt/c/Users/Public/a1260-boot.img"
WIN_STAGE_DOS='C:\Users\Public\a1260-boot.img'

IMG="$OUT_DIR/a1260-${SERIAL: -4}-xnu-emmc-384m-m7-${TAG}.img"
LOG="$OUT_DIR/xnu-emmc-384m-m7-${TAG}-hardware.txt.full"

mkdir -p "$OUT_DIR"
cd "$REPO_ROOT"

if [[ "$DO_PACK" -eq 1 ]]; then
  python3 outputs/A1260-iOS/boot/probe/build.py \
    --base "$BASE_IMG" \
    --xnu-entry "$KERNEL" \
    --emmc-root \
    --output "$IMG"
fi

sha256sum "$KERNEL" "$IMG"
cp "$IMG" "$WIN_STAGE_WSL"

if timeout 5 "$FASTBOOT_EXE" -s "$SERIAL" getvar product 2>&1 | grep -qi "product"; then
  echo "FASTBOOT_ALREADY_READY serial=$SERIAL"
else
  if timeout 5 "$ADB" -s "$SERIAL" get-state 2>/dev/null | grep -qE "device|recovery"; then
    echo "REBOOTING_TO_BOOTLOADER serial=$SERIAL"
    timeout 15 "$ADB" -s "$SERIAL" reboot bootloader || true
  fi
  READY=0
  for _ in $(seq 1 30); do
    if timeout 5 "$FASTBOOT_EXE" -s "$SERIAL" getvar product 2>&1 | grep -qi "product"; then
      READY=1
      break
    fi
    sleep 1
  done
  if [[ "$READY" -ne 1 ]]; then
    echo "ERROR: Windows fastboot device $SERIAL not ready" >&2
    exit 1
  fi
fi

timeout 60 "$FASTBOOT_EXE" -s "$SERIAL" boot "$WIN_STAGE_DOS"
echo "FASTBOOT_BOOT_SENT serial=$SERIAL tag=$TAG time=$(date +%T)"

BACK=0
LOOPS=$(( WAIT_SEC / 2 ))
for _ in $(seq 1 "$LOOPS"); do
  if timeout 5 "$ADB" -s "$SERIAL" get-state 2>/dev/null | grep -q "device"; then
    BACK=1
    break
  fi
  sleep 2
done

if [[ "$BACK" -ne 1 ]]; then
  echo "ERROR: Windows adb device $SERIAL did not return within ${WAIT_SEC}s" >&2
  exit 1
fi

BOOT_ID=$(timeout 15 "$ADB" -s "$SERIAL" shell 'cat /proc/sys/kernel/random/boot_id' | tr -d '\r\n')
echo "ANDROID_BACK serial=$SERIAL boot_id=$BOOT_ID time=$(date +%T)"

if ! timeout 30 "$ADB" -s "$SERIAL" shell 'su -c "cat /sys/fs/pstore/console-ramoops-0 2>/dev/null || cat /sys/fs/pstore/console-ramoops 2>/dev/null"' > "$LOG" || [[ ! -s "$LOG" ]]; then
  timeout 30 "$ADB" -s "$SERIAL" shell 'cat /sys/fs/pstore/console-ramoops-0 2>/dev/null || cat /sys/fs/pstore/console-ramoops' > "$LOG"
fi

echo "LOG_SAVED path=$LOG lines=$(wc -l < "$LOG")"
grep -E "A1260-SB-EINVAL|A1260-SIGKILL|Cache\.db-wal|IOS7LAB|FT6336U|touch=|fb_frames|SpringBoard|Setup|panic|status=" "$LOG" | grep -v "<?xml" | tail -n 80 || true
