/*
 * MT6580 AHB WLAN HIF (0x180f0000 PIO) implementation over MT6580WiFiBridge.
 *
 * Implements the exact register/burst protocol from Linux kernel7
 * drivers/net/wireless/mediatek/mt6580/os/linux/hif/ahb/ahb.c (PIO mode):
 *   - kalDevRegRead / kalDevRegWrite
 *   - HifAhbDmaEnhanceModeConf (MCR_WHIER dummy read + MCR_HSTCR burst setup)
 *   - kalDevPortRead / kalDevPortWrite (4 KiB chunked burst IOKit UserClient)
 *   - readl (for CONN_MCU_CPUPCR 0x18070160 debug dump)
 */

#include "precomp.h"
#include "mt6580_wifi_bridge.h"

BOOLEAN fgIsResetting = FALSE;
BOOLEAN fgIsUnderSuspend = FALSE;

static a1260_wifi_bridge_t *g_hif_bridge = NULL;

void xnu_hif_set_bridge(a1260_wifi_bridge_t *b)
{
    g_hif_bridge = b;
}

uint32_t readl(const volatile void *addr)
{
    uintptr_t a = (uintptr_t)addr;
    if (g_hif_bridge && a >= CONN_MCU_DRV_BASE && a < CONN_MCU_DRV_BASE + CONN_MCU_REG_LENGTH) {
        uint32_t v = 0;
        if (wifi_bridge_mcu_rd32(g_hif_bridge, (uint32_t)(a - CONN_MCU_DRV_BASE), &v) == 0)
            return v;
    }
    return 0;
}

BOOLEAN kalDevRegRead(IN GLUE_INFO_T *GlueInfo, IN UINT_32 RegOffset, OUT UINT_32 *pu4Value)
{
    if (!GlueInfo || !pu4Value) return FALSE;
    a1260_wifi_bridge_t *b = (a1260_wifi_bridge_t *)GlueInfo->xnu_bridge;
    if (!b) b = g_hif_bridge;
    if (!b) return FALSE;

    uint32_t v = 0;
    if (wifi_bridge_wlan_rd32(b, RegOffset, &v) != 0) {
        fgIsBusAccessFailed = TRUE;
        return FALSE;
    }
    *pu4Value = v;
    return TRUE;
}

BOOLEAN kalDevRegWrite(IN GLUE_INFO_T *GlueInfo, IN UINT_32 RegOffset, IN UINT_32 RegValue)
{
    if (!GlueInfo) return FALSE;
    a1260_wifi_bridge_t *b = (a1260_wifi_bridge_t *)GlueInfo->xnu_bridge;
    if (!b) b = g_hif_bridge;
    if (!b) return FALSE;

    if (wifi_bridge_wlan_wr32(b, RegOffset, RegValue) != 0) {
        fgIsBusAccessFailed = TRUE;
        return FALSE;
    }
    return TRUE;
}

static void HifAhbDmaEnhanceModeConf(IN GLUE_INFO_T *GlueInfo,
                                     UINT_32 BurstLen, UINT_32 PortId, UINT_32 TransByte)
{
    UINT_32 dummy = 0;
    UINT_32 aligned = ((TransByte & 0x3U) == 0U)
                      ? (TransByte & HSTCR_HSIF_TRANS_CNT)
                      : ((TransByte + 4U) & HSTCR_HSIF_TRANS_CNT);

    /* Workaround for MT6580/MT6628 HIF 92B/4B issue between two block xfers (ahb.c:2093) */
    kalDevRegRead(GlueInfo, MCR_WHIER, &dummy);
    kalDevRegRead(GlueInfo, MCR_HSTCR, &dummy);

    UINT_32 reg =
        ((BurstLen << HSTCR_AFF_BURST_LEN_OFFSET) & HSTCR_AFF_BURST_LEN) |
        ((PortId << HSTCR_TRANS_TARGET_OFFSET) & HSTCR_TRANS_TARGET) |
        aligned;
    kalDevRegWrite(GlueInfo, MCR_HSTCR, reg);
}

BOOLEAN kalDevPortRead(IN GLUE_INFO_T *GlueInfo, IN UINT_16 Port,
                       IN UINT_32 Size, OUT PUINT_8 Buf, IN UINT_32 MaxBufSize)
{
    if (!GlueInfo || !Buf || Size > MaxBufSize) return FALSE;
    if (Size == 0) return TRUE;
    if (fgIsResetting) return FALSE;
    if (GlueInfo->prAdapter && GlueInfo->prAdapter->fgIsFwOwn) return FALSE;

    a1260_wifi_bridge_t *b = (a1260_wifi_bridge_t *)GlueInfo->xnu_bridge;
    if (!b) b = g_hif_bridge;
    if (!b) return FALSE;

    if (Port == MCR_WRDR0)
        HifAhbDmaEnhanceModeConf(GlueInfo, HIF_BURST_4DW, HIF_TARGET_RXD0, Size);
    else if (Port == MCR_WRDR1)
        HifAhbDmaEnhanceModeConf(GlueInfo, HIF_BURST_4DW, HIF_TARGET_RXD1, Size);
    else if (Port == MCR_WHISR)
        HifAhbDmaEnhanceModeConf(GlueInfo, HIF_BURST_4DW, HIF_TARGET_WHISR, Size);

    UINT_32 total = (Size + 3U) & ~3U;
    UINT_32 done = 0;
    uint8_t tmp[4096];
    while (done < total) {
        UINT_32 chunk = total - done;
        if (chunk > 4096U) chunk = 4096U;
        if (done + chunk <= MaxBufSize && (((uintptr_t)(Buf + done)) & 3U) == 0U) {
            if (wifi_bridge_wlan_burst_rd(b, Port, Buf + done, chunk) != 0)
                return FALSE;
        } else {
            if (wifi_bridge_wlan_burst_rd(b, Port, tmp, chunk) != 0)
                return FALSE;
            UINT_32 copy = (done < Size) ? ((Size - done < chunk) ? (Size - done) : chunk) : 0;
            if (copy > 0) memcpy(Buf + done, tmp, copy);
        }
        done += chunk;
    }
    return TRUE;
}

BOOLEAN kalDevPortWrite(IN GLUE_INFO_T *GlueInfo, IN UINT_16 Port,
                        IN UINT_32 Size, IN PUINT_8 Buf, IN UINT_32 MaxBufSize)
{
    if (!GlueInfo || !Buf || Size > MaxBufSize) return FALSE;
    if (Size == 0) return TRUE;
    if (fgIsResetting) return FALSE;
    if (GlueInfo->prAdapter && GlueInfo->prAdapter->fgIsFwOwn) return FALSE;

    a1260_wifi_bridge_t *b = (a1260_wifi_bridge_t *)GlueInfo->xnu_bridge;
    if (!b) b = g_hif_bridge;
    if (!b) return FALSE;

    if (Port == MCR_WTDR0)
        HifAhbDmaEnhanceModeConf(GlueInfo, HIF_BURST_4DW, HIF_TARGET_TXD0, Size);
    else if (Port == MCR_WTDR1)
        HifAhbDmaEnhanceModeConf(GlueInfo, HIF_BURST_4DW, HIF_TARGET_TXD1, Size);

    UINT_32 total = (Size + 3U) & ~3U;
    UINT_32 done = 0;
    uint8_t tmp[4096];
    while (done < total) {
        UINT_32 chunk = total - done;
        if (chunk > 4096U) chunk = 4096U;
        if (done + chunk <= Size && (((uintptr_t)(Buf + done)) & 3U) == 0U) {
            if (wifi_bridge_wlan_burst_wr(b, Port, Buf + done, chunk) != 0)
                return FALSE;
        } else {
            memset(tmp, 0, chunk);
            if (done < Size) {
                UINT_32 copy = (Size - done < chunk) ? (Size - done) : chunk;
                memcpy(tmp, Buf + done, copy);
            }
            if (wifi_bridge_wlan_burst_wr(b, Port, tmp, chunk) != 0)
                return FALSE;
        }
        done += chunk;
    }
    return TRUE;
}

VOID glSetPowerState(IN GLUE_INFO_T *GlueInfo, IN UINT_32 ePowerMode)
{
    (void)GlueInfo;
    (void)ePowerMode;
}

VOID glDumpConnSysCpuInfo(P_GLUE_INFO_T prGlueInfo)
{
    (void)prGlueInfo;
    if (!g_hif_bridge) return;
    printf("CONNSYS CPUPCR:");
    for (int i = 0; i < 8; ++i) {
        uint32_t v = 0;
        wifi_bridge_mcu_rd32(g_hif_bridge, CONN_MCU_CPUPCR, &v);
        printf(" 0x%08x", v);
    }
    printf("\n");
}

VOID glSendResetRequest(VOID)
{
    fprintf(stderr, "WLAN: glSendResetRequest triggered\n");
}
