#!/usr/bin/env bash
set -euo pipefail

ROOT="/home/fuquan/Documents/Codex/2026-12-09/files-mentioned-by-the-user-a1260"
WIFI_DIR="$ROOT/outputs/A1260-iOS/wifi"
XNU_OS="$WIFI_DIR/xnu_os"
MTK="/home/fuquan/AIC/kernel7/drivers/net/wireless/mediatek/mt6580"
OUT_DIR="$ROOT/work/a1260-wifi"
OBJ_DIR="$OUT_DIR/obj"
mkdir -p "$OUT_DIR" "$OBJ_DIR"

CLANG="$ROOT/work/a1260-mesa-build/bin/ios-clang"
STUBS_SYS="$ROOT/work/a1260-mesa-build/ios613-stubs/libSystem.B.dylib"
STUBS_IOKIT="$ROOT/work/a1260-tools/stubs/IOKit.dylib"
STUBS_CF="$ROOT/work/a1260-tools/stubs/CoreFoundation.dylib"
LDID="$ROOT/work/a1260-mesa-build/bin/ldid"

BASE_CFLAGS=(
    -O2 -Wall -D_FORTIFY_SOURCE=0
    -I"$WIFI_DIR"
)

MTK_CFLAGS=(
    -O2 -D_FORTIFY_SOURCE=0 -DLINUX -DMT6628 -D_HIF_SDIO=1 -DDBG=0
    -DCFG_SUPPORT_AGPS_ASSIST=0 -DCFG_SUPPORT_TSF_USING_BOOTTIME=1
    -DCFG_SUPPORT_WAPI=0 -DCFG_SUPPORT_MCC=0 -DCFG_SUPPORT_XLOG=0
    -DCFG_SUPPORT_AEE=0 -DCFG_SUPPORT_HOTSPOT_2_0=0 -DCFG_HS20_DEBUG=0
    -DCFG_P2P_LEGACY_COEX_REVISE=0 -DCFG_ENABLE_GTK_FRAME_FILTER=0
    -DCFG_SUPPORT_MET_PROFILING=0 -DCFG_TC1_FEATURE=0 -DCFG_SRAM_SIZE_OPTION=1
    -DCFG_ENABLE_WIFI_DIRECT=0 -DCFG_ENABLE_BT_OVER_WIFI=0 -DCFG_SUPPORT_TDLS=0
    -DCFG_SUPPORT_CFG_FILE=0 -DCFG_ENABLE_WIFI_DIRECT_CFG_80211=0
    -I"$XNU_OS" -I"$WIFI_DIR" -I"$MTK/os" -I"$MTK/os/linux/include"
    -I"$MTK/os/linux/hif/ahb/include" -I"$MTK/include" -I"$MTK/include/nic"
    -I"$MTK/include/mgmt" -Wno-everything
)

LDFLAGS=(
    -nodefaultlibs
    "$STUBS_SYS"
    "$STUBS_IOKIT"
    "$STUBS_CF"
)

# 1. Build standalone WMT + AHB probe tool
"$CLANG" "${BASE_CFLAGS[@]}" \
    "$WIFI_DIR/mt6580_wifi_bridge.c" \
    "$WIFI_DIR/mt6580_wmt.c" \
    "$WIFI_DIR/mt6580_wmt_test.c" \
    -o "$OUT_DIR/mt6580_wmt_test" "${LDFLAGS[@]}"
[ -x "$LDID" ] && "$LDID" -S "$OUT_DIR/mt6580_wmt_test"

# 2. Compile 35 upstream MT6580 Gen2 WLAN core files (cached in obj/)
CORE_FILES=(
    common/dump.c common/wlan_lib.c common/wlan_oid.c
    nic/nic.c nic/nic_tx.c nic/nic_rx.c nic/nic_pwr_mgt.c nic/cmd_buf.c nic/que_mgt.c nic/nic_cmd_event.c
    mgmt/ais_fsm.c mgmt/aaa_fsm.c mgmt/assoc.c mgmt/auth.c mgmt/bss.c
    mgmt/cnm.c mgmt/cnm_timer.c mgmt/cnm_mem.c mgmt/hem_mbox.c mgmt/mib.c
    mgmt/privacy.c mgmt/rate.c mgmt/rlm.c mgmt/rlm_domain.c mgmt/rlm_obss.c
    mgmt/rlm_protection.c mgmt/rsn.c mgmt/saa_fsm.c mgmt/scan.c mgmt/scan_fsm.c
    mgmt/sec_fsm.c mgmt/swcr.c mgmt/roaming_fsm.c mgmt/hs20.c mgmt/stats.c
)

CORE_OBJS=()
for f in "${CORE_FILES[@]}"; do
    obj="$OBJ_DIR/$(echo "$f" | tr '/' '_').o"
    CORE_OBJS+=("$obj")
    if [ ! -f "$obj" ] || [ "$MTK/$f" -nt "$obj" ] || [ "$XNU_OS/gl_os.h" -nt "$obj" ]; then
        "$CLANG" "${MTK_CFLAGS[@]}" -c "$MTK/$f" -o "$obj"
    fi
done

# 3. Compile our XNU KAL + AHB HIF + WPA2 + en0 DHCP + daemon
"$CLANG" "${MTK_CFLAGS[@]}" -c "$WIFI_DIR/xnu_ahb_hif.c" -o "$OBJ_DIR/xnu_ahb_hif.o"
"$CLANG" "${MTK_CFLAGS[@]}" -c "$WIFI_DIR/xnu_kal.c" -o "$OBJ_DIR/xnu_kal.o"
"$CLANG" "${BASE_CFLAGS[@]}" -c "$WIFI_DIR/mt6580_wifi_bridge.c" -o "$OBJ_DIR/mt6580_wifi_bridge.o"
"$CLANG" "${BASE_CFLAGS[@]}" -c "$WIFI_DIR/mt6580_wmt.c" -o "$OBJ_DIR/mt6580_wmt.o"
"$CLANG" "${BASE_CFLAGS[@]}" -c "$WIFI_DIR/wpa2_psk.c" -o "$OBJ_DIR/wpa2_psk.o"
"$CLANG" "${BASE_CFLAGS[@]}" -c "$WIFI_DIR/en0_net.c" -o "$OBJ_DIR/en0_net.o"
"$CLANG" "${BASE_CFLAGS[@]}" -c "$WIFI_DIR/apple80211_xnu.c" -o "$OBJ_DIR/apple80211_xnu.o"
"$CLANG" "${BASE_CFLAGS[@]}" -c "$WIFI_DIR/mt6580_wifid.c" -o "$OBJ_DIR/mt6580_wifid.o"

"$CLANG" \
    "$OBJ_DIR/mt6580_wifid.o" \
    "$OBJ_DIR/apple80211_xnu.o" \
    "$OBJ_DIR/mt6580_wifi_bridge.o" \
    "$OBJ_DIR/mt6580_wmt.o" \
    "$OBJ_DIR/wpa2_psk.o" \
    "$OBJ_DIR/en0_net.o" \
    "$OBJ_DIR/xnu_ahb_hif.o" \
    "$OBJ_DIR/xnu_kal.o" \
    "${CORE_OBJS[@]}" \
    -o "$OUT_DIR/mt6580_wifid" "${LDFLAGS[@]}"
[ -x "$LDID" ] && "$LDID" -S "$OUT_DIR/mt6580_wifid"

ls -lh "$OUT_DIR/mt6580_wmt_test" "$OUT_DIR/mt6580_wifid"
