# iPod5,1 iOS 6.1.3 用户空间兼容性

## 固件身份

**Verified**。通过 HTTP Range 从 Apple 官方 IPSW 读取 ZIP 中的 `BuildManifest.plist` 和 `Restore.plist`，经 ZIP CRC 和 plist 解析确认 `ProductVersion=6.1.3`、`ProductBuildVersion=10B329`、`SupportedProductTypes=[iPod5,1]`。两个 BuildIdentity 均显示 `DeviceClass=n78ap`、`ApChipID=0x8942`，引用 `kernelcache.release.n78` 与 `048-2630-005.dmg`。[Apple 固件归档](https://secure-appldnld.apple.com/iOS6.1/091-2520.20130319.5gty7/iPod5,1_6.1.3_10B329_Restore.ipsw) · [Apple iOS 6 发布说明](https://support.apple.com/en-ca/102995)

| 已读取项 | 字节 | SHA-256 |
| --- | ---: | --- |
| `BuildManifest.plist` | 18736 | `eaf5afa29d43b5c1b41faaf6e102195f7ee29148e9aca16526f7c0d1bfd39e71` |
| `Restore.plist` | 2086 | `6ff6b551ff4fb31b49573846edead61690df9387a04f1d7b03f3347e0747918a` |

**Verified**。完整 Apple IPSW 已保存至工作目录的 `work/a1260-ios613`，全部 ZIP 成员通过 CRC 检查。系统卷以 `encrcdsa` 开头，内核缓存为 IMG3 封装。

| 原始输入 | 字节 | SHA-256 |
| --- | ---: | --- |
| `iPod5,1_6.1.3_10B329_Restore.ipsw` | 936891855 | `5f89884a98dd51ab08d9e91edb31e2852f391403e16ca897e55a4b4da13cdc1a` |
| `048-2630-005.dmg` | 907099648 | `580d9a25a0e581b17ee19eb18ec03378f5527e024b007a97c1f29997c6cbc35d` |
| `kernelcache.release.n78` | 7791396 | `7ea0e56ba303b8badaa50c2ed5ca66c33b34412ffbf294c8b765976aa885f37f` |

## 原版用户空间 ABI

用同一版本的公开固件资料在主机读取系统镜像中的 HFSX 卷。`SystemVersion.plist` 再次确认 iOS 6.1.3（10B329）。LLVM Mach-O 头和加载命令记录保存在 `work/a1260-ios613/evidence`。[10B329 固件资料](https://theapplewiki.com/wiki/Keys%3ABrightonMaps_10B329_%28iPod5%2C1%29)

| 卷内文件 | CPU 和加载信息 | SHA-256 |
| --- | --- | --- |
| `/usr/lib/dyld` | ARMv7，`MH_DYLINKER`，首选基址 `0x2fe00000`、`LC_UNIXTHREAD` PC `0x2fe01028` | `6623eebdda4dc76bb18fd60afd4bf87e90e2f7d02eca92776fb1f938d9a1f672` |
| `/sbin/launchd` | ARMv7 PIE，`LC_MAIN` 文件偏移 `12057`，解释器 `/usr/lib/dyld`，依赖 libbsm 和 libSystem | `34740f82d27d6a210d46fd32b35b154aa5e91388f74248c78f40c2d7f6df38de` |
| `/bin/launchctl` | ARMv7 PIE，`LC_MAIN` 文件偏移 `2433`，依赖 CoreFoundation、IOKit 和 libSystem | `5a1cdde445b788eac70d2c1cba7e0dd747e3bc803353b22f16ea3b6d5d5d7d27` |
| `dyld_shared_cache_armv7` | `dyld_v1   armv7`，244,486,558 字节，570 个映像 | `c08513de1f5ef3f437d08272030cf16ae47336856f0bd1644c7784b325cc9c58` |

原版 `kernelcache.release.n78` 解包后为 ARMv7 Mach-O，14,188,544 字节，Adler-32 为 `d30934ef`，SHA-256 为 `652daa3e5c8d65cb61103812f3f2dd50c5c647a0be724015963f70ab148d74cc`。REA 的产物记录为 `dyld.artifact.rea.json` 和 `kernelcache.artifact.rea.json`。共享缓存的布局及四个依赖库所在的映像地址见 `cache-abi.json`。

共享缓存的原始虚拟地址区间为 `[0x30000000, 0x39398000)`（RX）、`[0x39398000, 0x3ae15000)`（RW）和 `[0x3ae15000, 0x3c92c000)`（R），全部落在移植内核的 ARM 共享区范围内。缓存约 233 MiB，超出 1 MiB 调试 RAM 根卷。完整用户空间还需要可读取持续供页的文件后端。

沿原版 `launchd` 的 libbsm、libSystem 两个直接依赖递归读取缓存中的 Mach-O 加载命令，得到 28 个不同映像，全部路径在缓存目录中有记录。它们除 `__LINKEDIT` 之外的文件段合计 3,289,088 字节。这个统计未计入重定位、符号信息和运行时加载的依赖。依赖图已保存在 `work/a1260-ios613/evidence/launchd-cache-dependencies.json`。

尾号 `2401` 的 LK 报告 Fastboot 下载上限为 `0x08000000`（128 MiB）。主机生成的 320 MiB HFS+ 测试卷包含原版 dyld、launchd 和完整共享缓存，通过卷检查和缓存 SHA-256 校验。含该 gzip 卷的 123,625,472 字节镜像已在 2401 上完成临时下载、完整解压和只读挂载。原版 dyld 已成功打开并读取共享缓存，随后系统调用 438 返回 `EINVAL`，导致 dyld 回退至逐文件查找库。卷和日志保存在 `work/a1260-ios613`。[真机传输记录](../boot/probe/README.md#经-android-initrd-传输压缩根卷)

## 分阶段检查

| 项目 | 状态与验收记录 |
| --- | --- |
| Mach-O / dyld / PID 1 | 自制静态 ARMv7 Mach-O 和 `LC_LOAD_DYLINKER` 解释器交接已在 2401 通过。原版 dyld 在 2401 上执行 ARM 和 Thumb 用户态指令。对齐配置、iOS 6 commpage 和五字 Mach VM 分配 ABI 均已通过实机验证。原版共享缓存的四条映射已成功提交，TLB 修正后 PID 1 越过重复写异常并执行到缓存内的 `libxpc.dylib`。原版 `launchd` 主入口与持续运行仍待验证。[真机实时日志](../boot/probe/README.md#10b329-原版-launchd-与实时-pstore) |
| shared cache、VM 与 commpage | **Likely** 需要 Nano 中按 iOS 版本拆分的共享区/VM 适配。源码同时有 5/6、7、8/9、10 路径。以 10B329 的实际 cache header、mapping、页大小、slide 及 commpage 符号验证，记录首个不兼容调用或结构。[xnu/osfmk/arm/ios7_compat.h](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/arm/ios7_compat.h#L50-L75) · [xnu/osfmk/vm/vm_shared_region.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/vm/vm_shared_region.c#L625-L658) · [xnu/osfmk/arm/pmap.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/arm/pmap.c#L204-L218) |
| Mach IPC、BSD 与 libSystem | **Likely** 需要精确核对 `mach_vm_map` trap、端口/MIG、线程/TLS、pthread 同步和 signals。优先用开源最小探针验证发送接收、映射解除、进程启动、异常与线程。再逐个记录 libSystem/libobjc/Foundation 启动时的未实现 syscall、陷阱及符号。同期 Apple 公开 2050.22.13 的表只作参考。[xnu/osfmk/ipc/mach_kernelrpc.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/ipc/mach_kernelrpc.c#L231-L256) · [xnu/osfmk/arm/ios7_compat.h](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/arm/ios7_compat.h#L50-L70) · [bsd/kern/syscalls.master](https://github.com/apple-oss-distributions/xnu/blob/cc8a9b0ce917bb7115f5c97a78b38db871557db0/bsd/kern/syscalls.master#L456-L468) |
| HFS+ 与 RootFS | **Likely**。先从自有最小 ramdisk 验证挂载和 PID 1，再检查原版系统的文件大小写、权限、UID/GID、硬链接、软链接与扩展属性。eMMC 第一阶段只读。Sweet 的流程说明如何保留元数据，它针对现代 APFS/Cryptex 组织，iOS 6 的原包需要按实际镜像结构处理。[xnu/iokit/bsddev/IOKitBSDInit.cpp](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/iokit/bsddev/IOKitBSDInit.cpp#L397-L411) · [tools/mkiosroot.sh](https://github.com/dipa-studio/ios-sweet/blob/45263bee51df4a0f55cdf9c649af886399488ddb/tools/mkiosroot.sh#L1-L15) |
| IOKit / 图形 / 设备信息 | **Unknown（10B329）**。从 launchd jobs 与运行日志确定 MobileGestalt、IOSurface、IOMobileFramebuffer、IOHID UserClient、backboardd 和 SpringBoard 的实际类、属性与 selector。先记录首个服务匹配失败，逐项补足。[xnu/patches/0046-sweet-iosurface-iomfb.patch](https://github.com/dipa-studio/ios-sweet/blob/45263bee51df4a0f55cdf9c649af886399488ddb/xnu/patches/0046-sweet-iosurface-iomfb.patch#L1005-L1027) · [n31/tools/build_ios6_rootfs.py](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/build_ios6_rootfs.py#L301-L320) |

**Rejected**。Nano 的 6.1.6（10B500）混合 RootFS 直接作为目标交付。其输入来自 iPhone 3GS 和 iPod touch 4，布局和硬件绑定也已改过。其可参考之处是定位旧版 ABI、守护进程顺序和分辨率。[n31/tools/build_ios6_rootfs.py](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/build_ios6_rootfs.py#L1-L12) · [n31/tools/build_ios6_rootfs.py](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/build_ios6_rootfs.py#L40-L49)

后续证据按「固件 build / 文件 SHA-256 / Mach-O slice 或 cache / 可重现探针 / 实际结果」记录。M5 验收要求 10B329 的 launchd、基础服务和至少一个原版非图形程序持续运行。

## 已验证的 M5 与全量 10B329 eMMC 启动证据

- **M5（RAMDisk 与 eMMC 双向实机验证通过）**：
  - 修复 `bsd/kern/kern_exec.c` 中 iOS 6 `posix_spawn` 的 `attr_size` 截断拷贝与 `PSPA_IMP_WATCHPORTS`（`port_type == 3`）。
  - 288 MiB RAMDisk（`2fe78aea...`，boot ID `e8e68c3e-8a9e-4ac0-a134-42a51400aead`）及 288 MiB eMMC `/dev/disk1` + 内存 COW（`43081522...`，boot ID `35f4fdb2-f6f1-4999-9910-44702e36d13a`）均在 2401 实机上完整跑通原版 `10B329`：`launchd` → `launchctl` → `fsck`（exit 0）→ `mount`（exit 0）→ `mount_hfs`（`err=0`）→ `syslogd` + `notifyd` 并发持续运行。
- **1.26 GiB 全量原版 `BrightonMaps10B329.N78OS`（HFSX + `decmpfs` Type 3/4）实机启动验证**：
  - 实测镜像 `374c0931d599253cb3e7e7565454a6a7f4156b077f9af62447eac0e9d0bb373f`（boot ID `8f826345-08b1-40e5-a30e-317951d3d5d6`，日志 `work/a1260-windows-A12601A183202401/xnu-emmc-root-full-10b329-v3-hardware.txt.full`）。
  - 内建 `decmpfs` Type 3（26,053 个文件）与 Type 4（2,941 个文件）zlib 透明解压后，直接从 eMMC `/data/a1260-ios613.hfs` 挂载并跑通 `launchd`、`launchctl`、`fsck`、`mount`、`mount_hfs`、`/usr/libexec/FinishRestoreFromBackup`（exit 0）及 `/usr/libexec/cc_fips_test`（创建 `/var/db/FIPS`）。
  - 下一步重点：开启内核/用户态数据缓存（`SCTLR.C`）以加速 `cc_fips_test` 与后续 LaunchDaemons 启动，进入 M6（`IOMobileFramebuffer` / `IOSurface` / `backboardd` / `SpringBoard`）与 M7（FT6336U I2C 触摸）。
