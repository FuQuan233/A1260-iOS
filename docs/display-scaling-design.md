# 480×800 显示与触摸坐标设计

## 从已验证的 scanout 开始

- **Verified**。历史 Linux 接管了 A1260 的 JD9161 480×800 MIPI DSI，前景 OVL 层历史地址 `0xbfb77000`、32 bpp、pitch 1920，八色条经真机观察。MIPI 线上是双 lane RGB888。XNU 第一次显示试验拟保留 LK 管线，每次读取活动层和 RGB 顺序。Linux DRM 的第二条路径也验证过 XRGB8888 独立 scanout。[LK 接管与彩条](https://github.com/FuQuan233/android_kernel_aic_a1260/blob/4a55151a0c259c15c991f9f3268f50b5537f6e84/Documentation/arm/mediatek/wt6580-stock-display.rst#L114-L140) · [独立 scanout](https://github.com/FuQuan233/android_kernel_aic_a1260/blob/4a55151a0c259c15c991f9f3268f50b5537f6e84/Documentation/arm/mediatek/wt6580-stock-display.rst#L239-L249)
- **Verified（参考）**。Sweet 的 IOSurface/IOMobileFramebuffer 在内核注册服务，用 CPU 做 framebuffer copy/缩放，提交与呈现可分离并由定时器节流。其 iOS 16 UserClient、像素尺寸和 SoC 寄存器为 A1260 的 **Rejected** 直接实现。[xnu/patches/0046-sweet-iosurface-iomfb.patch](https://github.com/dipa-studio/ios-sweet/blob/45263bee51df4a0f55cdf9c649af886399488ddb/xnu/patches/0046-sweet-iosurface-iomfb.patch#L1005-L1027) · [xnu/patches/0056-sweet-fb-throttled-present.patch](https://github.com/dipa-studio/ios-sweet/blob/45263bee51df4a0f55cdf9c649af886399488ddb/xnu/patches/0056-sweet-fb-throttled-present.patch#L48-L76)
- **Likely**。A1260 使用独立的物理 scanout 描述（地址、pitch、格式、宽高、方向），单色、四角标记及彩条通过后，增加 ARM32 的共享 surface、呈现队列和 CPU 复制。10B329 的 IOMobileFramebuffer/IOSurface 要求经服务探针确认后再连接 backboardd 和 SpringBoard。Mali-400 加速留到软件路径稳定后。面板实际供电为 **Unknown**。[板级供电状态](https://github.com/FuQuan233/android_kernel_aic_a1260/blob/4a55151a0c259c15c991f9f3268f50b5537f6e84/arch/arm/boot/dts/mediatek/mt6580-wt6580-we-n-drm.dts#L29-L34)

## UIKit 适配

**Verified（Nano 源码）**。`n31/tools/n31_ui_tweak.c` 定义 Zoom 模式、基于 Bundle ID 取配置、通过 Objective-C runtime 替换 `UIScreen` 方法，并对窗口、键盘、弹窗路径做调整。iOS 6.1.6 的 RootFS 脚本把它接到 SpringBoard。其逻辑尺寸、模式默认值和私有 method 仅针对已检查的实现。10B329 的确切 UIKit 行为为 **Unknown**。[n31/tools/n31_ui_tweak.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/n31_ui_tweak.c#L221-L229) · [n31/tools/n31_ui_tweak.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/n31_ui_tweak.c#L3446-L3534) · [n31/tools/n31_ui_tweak.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/n31_ui_tweak.c#L3639-L3695) · [n31/tools/n31_ui_tweak.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/n31_ui_tweak.c#L7494-L7638) · [n31/tools/build_ios6_rootfs.py](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/build_ios6_rootfs.py#L308-L318)

**Likely**。布局至少使用五份状态，分别为物理 framebuffer、UIKit 逻辑屏、应用窗口、CoreAnimation 合成表面、方向/缩放/裁切后的显示 viewport。每次模式变更同时更新渲染变换和输入逆变换。先保留 iPod5,1 资源选择和 UIKit scale 的实际值，验证后再增加应用级覆盖。

| 模式 | 几何与输入处理 |
| --- | --- |
| Automatic | 为应用选定已验证的布局或等比 Fit，配置按 Bundle ID 存储。 |
| Adaptive | 按应用测试结果使用可重新排版的逻辑空间，变更须同步输入坐标。 |
| Scale to Fit | 等比取 `s=min(480/W,800/H)`，按中心对齐，拒绝留边区触摸。 |
| Scale to Fill | 等比取 `s=max(480/W,800/H)`，按中心裁切，逆变换到可见内容范围。 |
| Stretch to Fill | 采用 `sx=480/W` 与 `sy=800/H` 两个比例，各轴使用对应逆变换。 |

**Verified（几何）**。以 640×1136 为试验输入，Fit 输出约 450.70×800，左右各留约 14.65 px。Fill 输出 480×852，上下各裁切 26 px。Stretch 的比例为 0.75 和约 0.704225。设内容在面板上的偏移为 `(tx,ty)`，触摸校准与旋转已转换到物理面板坐标 `(xp,yp)`，逆映射为 `((xp-tx)/sx,(yp-ty)/sy)`。绘制和触摸应使用同一舍入后的 viewport；点击落在留边时丢弃整次接触状态，避免发送孤立的移动或抬起。

**Likely**。验收按「内核彩条及读回 → 合成测试图与触摸四角/中心 → SpringBoard 与两个互补布局应用 → 键盘、弹窗、锁屏、旋转及多点」推进。单帧 480×800×4 为 1,536,000 B，CPU 刷新节奏以实测帧时间与撕裂为依据。
