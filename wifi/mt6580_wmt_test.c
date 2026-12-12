#include "mt6580_wifi_bridge.h"

#include <stdio.h>
#include <unistd.h>

/* AHB WLAN HIF registers at 0x180f0000 (from nic/mt6628_reg.h / hif_reg.h) */
#define MCR_WCIR    0x0000U
#define MCR_WHLPCR  0x0004U
#define MCR_WSDIOCSR 0x0008U
#define MCR_WHCR    0x000cU
#define MCR_WHISR   0x0010U
#define MCR_WHIER   0x0014U
#define WHLPCR_FW_OWN_REQ_CLR (1U << 9)
#define WHLPCR_FW_OWN_REQ_SET (1U << 8)

int main(void)
{
    a1260_wifi_bridge_t b;
    if (wifi_bridge_open(&b) != 0)
        return 1;

    printf("Opened MT6580WiFiBridge: emi=0x%08x r6_va=%p (%u B)\n",
           b.emi_base, b.emi_r6_va, b.emi_r6_size);

    uint32_t pmic_cid = 0;
    if (wifi_bridge_paldo(&b, PALDO_PMIC_CID, 0, &pmic_cid) == 0)
        printf("MT6350 PMIC CID = 0x%04x\n", pmic_cid);

    if (mt6580_wmt_bringup_wifi(&b, "/etc/firmware") != 0) {
        fprintf(stderr, "WMT bring-up failed!\n");
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 2;
    }

    /* Take driver ownership of AHB WLAN HIF (0x180f0000) and read WCIR! */
    uint32_t whlpcr = 0, wcir = 0;
    wifi_bridge_wlan_rd32(&b, MCR_WHLPCR, &whlpcr);
    printf("WLAN pre-own WHLPCR=0x%08x\n", whlpcr);
    wifi_bridge_wlan_wr32(&b, MCR_WHLPCR, WHLPCR_FW_OWN_REQ_CLR);
    for (int i = 0; i < 100; ++i) {
        wifi_bridge_wlan_rd32(&b, MCR_WHLPCR, &whlpcr);
        if (whlpcr & WHLPCR_FW_OWN_REQ_SET)
            break;
        usleep(1000);
    }
    wifi_bridge_wlan_rd32(&b, MCR_WCIR, &wcir);
    uint32_t whisr = 0, whcr = 0;
    wifi_bridge_wlan_rd32(&b, MCR_WHISR, &whisr);
    wifi_bridge_wlan_rd32(&b, MCR_WHCR, &whcr);
    printf("WLAN post-own WHLPCR=0x%08x WCIR=0x%08x (chip=0x%04x rev=%u) WHCR=0x%08x WHISR=0x%08x\n",
           whlpcr, wcir, wcir & 0xffffU, (wcir >> 16) & 0xfU, whcr, whisr);

    uint64_t info[8] = {0};
    wifi_bridge_get_info(&b, info);
    printf("Bridge info: chip=0x%llx pwr=%llu en0=%llu btifIrq=%llu bgfIrq=%llu wlanIrq=%llu mpuViol=0x%llx\n",
           (unsigned long long)info[1], (unsigned long long)info[2],
           (unsigned long long)info[3], (unsigned long long)info[4],
           (unsigned long long)info[5], (unsigned long long)info[6],
           (unsigned long long)info[7]);

    mt6580_wmt_shutdown_wifi(&b);
    wifi_bridge_close(&b);
    return 0;
}
