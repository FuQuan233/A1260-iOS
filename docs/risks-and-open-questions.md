# A1260 技术决策与待验证问题

## 决策记录

- **Likely**。M1 固定 `Garysss123/xnu-hd2@8137aa25cd2188a270711e74b2a63346f381f67d`。先收敛 ARM32 原有配置的真实构建，再加独立 MT6580 Platform Expert。Nano 同源树只按 10B329 的实测缺口提取兼容逻辑。参见 [XNU 基线比较](xnu-baseline-comparison.md)。
- **Likely**。Booter 采用 WT6580 历史 Android boot v0 装载契约、自有 ARM32 shim 与 ARM32 ADT/boot_args。优先使用已验证的 RAM 执行路径，以串口探针记录 LK 交接，再跳入 XNU。参见 [启动交接设计](boot-chain-design.md)。
- **Likely**。第一批为 UART0、CPU0 ARMv7 初始化、GIC 与 SYSIRQ、Timer、VM 和 Platform Expert。优先保留 LK 时钟和电源配置，GPT 与 ARM 物理定时器互为对照。首个 XNU 有稳定的串口、IRQ 与定时器后再加 ramdisk 和 MSDC 只读。参见 [硬件清单](mt6580-hardware-inventory.md)。
- **Likely**。GUI 先接管 LK scanout，再连接 IOSurface、IOMobileFramebuffer 和触摸。6.1.3 的应用缩放验证安排在基本用户空间之后。参见 [显示设计](display-scaling-design.md) 和 [用户空间兼容性](ios613-userland-compatibility.md)。

## 未完成的验收

| 问题 | 状态 | 闭环条件 |
| --- | --- | --- |
| ARM32 XNU 构建 | **Verified（ARMPBA8）** | 基于固定 HD2 源码和 Linux 构建补丁的 `DEVELOPMENT ARM ARMPBA8` 已完成干净构建与产物检查。Leo 的专用扫描输出缺实现，A1260 后续接独立 MT6580 平台实现。 |
| A1260 PCB 与当前启动链 | **Unknown** | 核对 PCB 丝印、当前设备 LK/Preloader、支持的临时启动模式与恢复入口。已实测 Fastboot RAM 临时启动和 Android pstore 读回。 |
| 内存与 CPU 入口 | **Verified（Mach VM 与内核堆）** | XNU 在校验后的 32 MiB 窗口完成 L1/L2 切换、GPT MMIO 映射、Mach VM 初始化，以及两页内核内存的映射、读写与回收。完整设备内存管理和用户态 VM 待验证。 |
| 单核调度与时钟 | **Verified（线程切换与定时唤醒）** | 真机完成启动线程与调度维护线程的往返切换，并由 PPI 29 唤醒两次限时等待。持续调度、抢占压力和 SMP 待验证。 |
| IOKit 平台初始化 | **Verified（平台匹配与资源发布）** | 真机上的 `AppleARMPE` 匹配 A1260 并发布定时器与 GIC 服务，IOKit 解析了两个 GIC MMIO 区间。存储和显示驱动待接入。 |
| BSD 与 RAM 根卷 | **Verified（只读 HFS+）** | 真机执行 BSD 引导并从 `md0` 挂载 HFS+，通过 VFS 读回并校验 15 字节标记。原版 RootFS 与 eMMC 仍待验证。 |
| ARMv7 静态 PID 1 | **Verified（尾号 2401 真机）** | 静态 Mach-O 由 BSD 加载到用户态，完成 `getpid` 和带检查值的 `exit`。Android pstore 记录了用户态 CPSR 和返回值。持续运行与动态链接待验证。 |
| ARMv7 Mach-O 解释器交接 | **Verified（尾号 2401 真机）** | `LC_LOAD_DYLINKER` 从 HFS+ 加载自制解释器，解释器从初始栈找到主程序头，处理首次读缺页后将控制权交给 PID 1。符号绑定、共享缓存与原版 dyld 待验证。 |
| eMMC 与恢复证据 | **Unknown（当前设备）** | 从运行系统或可靠恢复环境只读核对主/备 GPT、每个分区起止 LBA 与恢复副本，查验两端 hash。现有原厂 boot 的备份 hash 已复算，历史按名分区表已定位。 |
| 10B329 ARM32 ABI | **Unknown** | 从目标可访问产物核对 Mach-O subtype、指令/ABI、shared cache 与入口，再以最小探针逐项验证。6.1.6 的 Nano 结果用于定位，原版 10B329 单独验收。 |
| 图形与触摸 | **Likely / Unknown** | Linux 已验证 framebuffer 彩条和单指输入，XNU 尚需验证 cache/scanout、10B329 的 IOKit 服务调用、触摸逆变换和 SpringBoard。 |

**Verified**。已交付 M0 审计文档和 M1 ARM32 内核产物。A1260 真机上的 XNU 已通过 Mach VM、单核调度、硬件定时唤醒、IOKit 平台初始化、BSD 只读根卷，并运行了 [静态 ARMv7 PID 1](../boot/probe/README.md#xnu-静态-armv7-pid-1-探针)。持续调度、动态链接和 10B329 用户空间 ABI 仍待验证。参考仓库的版本、构建依赖和许可证见 [源码审计](repository-audit.md)。

**Likely**。有真机条件时先收集只读的设备身份、运行 FDT、分区视图和启动入口日志。若后来确有需要写入的试验，应先核对设备、目标 LBA、完整可恢复备份、hash 与恢复入口，再独立确认具体操作。本轮主机侧只读取 AIC 源码和历史记录。
