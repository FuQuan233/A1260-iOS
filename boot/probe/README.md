# A1260 无串口启动探针

镜像基于 `~/AIC/lineage24/out/target/product/a1260/boot.img`。LK 启动探针后，探针读取入口状态和板级 FDT。画屏版会核对当前 OVL/RDMA 模式、前景层格式、pitch 与 framebuffer 地址范围，符合已知配置时短暂显示 `A1260 PROBE / LINUX NEXT` 和三条彩色标记。两个版本都会把诊断记录追加到 Android kernel 的 ramoops console，然后在同一次启动中跳入原来的 Linux zImage。Linux zImage、附带 DTB、Android ramdisk 的内容在打包后逐字节核对。

原厂启动链、Android 系统和调试探针可以通过同一个临时引导流程使用。镜像只供 WT6580_WE_N 上对应的 A1260 LineageOS 构建测试。若当前设备运行的 LineageOS 与本机打包基底不同，使用与设备中 system/vendor 配套的 A1260 `boot.img` 重新构建探针。

## 临时启动和读日志

从交付目录 `A1260-iOS` 运行，先核对 Fastboot 产品为 `WT6580_WE_N`，再使用 RAM 启动命令。

```sh
fastboot getvar product
fastboot boot ./a1260-no-uart-probe.img
```

如果画屏版停在 LK 画面，或只想验证日志，使用 `fastboot boot ./a1260-log-only-probe.img`。日志版省去显示 MMIO 和延时。本机 WT6580_WE_N 已用日志版验证过 `fastboot boot`。不同 LK 版本的行为需按实际设备核对。

进入 Android 后，在这一轮启动中读取 pstore。

```sh
adb wait-for-device
adb shell 'cat /sys/fs/pstore/console-ramoops-0 /sys/fs/pstore/console-ramoops 2>/dev/null' |
  grep 'A1260-PROBE'
```

若当前用户读不到 pstore，已有 root ADB 的调试构建可用 `adb root` 后重试。Android 的 BootReceiver 也可能把该 console 收入 `SYSTEM_LAST_KMSG`，可以从系统 DropBox 查找。

```sh
adb shell dumpsys dropbox --print SYSTEM_LAST_KMSG | grep 'A1260-PROBE'
```

`entry` 行含 CPSR、SCTLR、r1 和 FDT 地址。第二行里的 `screen=painted` 表示探针已完成 framebuffer 写入，`screen=skipped` 表示读到的 scanout 参数不接受画屏，`screen=disabled` 表示用了日志版。真机能否显示还取决于 LK 是否留下运行中的显示管线。若只有 `entry`，记录说明已进入探针，尚未确认显示检查结束。

## 记录存放位置

日志使用 WT6580 已有的物理 DRAM console 区 `0x83fbf000`，长度 64 KiB。探针按 Linux console ring 格式追加检查点。日志缓冲接近满时会覆盖对应数量的最旧字节。随后 Linux 通过 pstore 收取旧 console 内容，因此同一次启动即可读回。若入口 CPU 状态或 FDT 未通过核对，探针直接把原始参数交给 Linux。

实现依据为 AIC/WT6580 板级源码与实测历史。相关链路见 [启动交接设计](../../docs/boot-chain-design.md)。[Linux ARM 启动约定](https://docs.kernel.org/arch/arm/booting.html) · [Linux ramoops 格式说明](https://docs.kernel.org/admin-guide/ramoops.html)

## 构建与模拟

需要 Python 3、`fdtget`、ARM 编译工具 `clang`、`ld.lld`、`llvm-objcopy`，以及现有 AIC 仓库中的 WT6580 打包器。构建脚本默认使用本机 AIC LineageOS 产物和 Android Clang 20 路径。可传 `--base`、`--aic-root`、`--llvm-bin` 指定相同板子的其他构建。

```sh
python3 boot/probe/build.py --output a1260-no-uart-probe.img
python3 boot/probe/build.py --log-only --output a1260-log-only-probe.img
```

用 Unicorn 2.1.4 可执行包装后的 ARM 代码，测试当前 LineageOS DTB 以及从本地历史采集恢复的 LK vendor DTB。测试在原 Linux 入口处停止，并核对原寄存器及画屏、pstore 写入。

```sh
dtc -q -I fs -O dtb -o /tmp/a1260-vendor.dtb \
  "$HOME/AIC/out/wt6580-reference/device-tree"
python3 -B boot/probe/test_probe.py a1260-no-uart-probe.img --vendor-dtb /tmp/a1260-vendor.dtb
python3 -B boot/probe/test_probe.py a1260-log-only-probe.img --log-only --vendor-dtb /tmp/a1260-vendor.dtb
```

两个成品都已通过主机检查和 ARM 模拟。

## 真机结果

2026-12-09 在 WT6580_WE_N 上用 Fastboot 临时启动日志版。镜像发送和启动命令均返回 `OKAY`。随后 Android 报告 `ro.product.device=a1260`、`sys.boot_completed=1`、内核 `6.18.32-wt6580-bringup+`。从同一次启动的 `/sys/fs/pstore/console-ramoops-0` 读回如下记录。

```text
A1260-PROBE entry cpsr=600001d3 sctlr=00c5087a r1=000019b4 fdt=8e000000
A1260-PROBE screen=disabled next=linux
```

本机已有的 ADB 服务监听 5038。复核时可用 `~/AIC/out/wt6580-host-tools/platform-tools/adb -P 5038 -s <A1260序列号> shell grep -a A1260-PROBE /sys/fs/pstore/console-ramoops-0`。同日用画屏版临时启动后，从同一次 Android 启动的 pstore 读到真机显示层数据和完成标记。

尾号 `2401` 的 A1260 可用 Windows 原生 `adb.exe -s A12601A183202401`，USB 共享给 WSL 时可通过镜像网络访问 `adb.exe -H 127.0.0.1 -P 5038 -s A12601A183202401`。设备原系统的日志路径为 `/sys/fs/pstore/console-ramoops`，可用设备已有的 `su 0` 读取。设备经用户解锁后，Windows Fastboot 报告 `unlocked: yes`，已接受 `fastboot.exe -s A12601A183202401 boot <镜像>`。

已安装的 Recovery 以 `0123456789ABCDEF` 在 Windows 原生 ADB 服务上枚举，`adb pull` 能取到 `/default.prop`，`adb shell` 报缺少 `/system/bin/sh`，ADB 的两个 pstore console 路径也均未提供日志。已重启回原 Android 并确认 `sys.boot_completed=1`。实验 RootFS 仍从 RAM 加载。

```text
A1260-PROBE ovl=00000001 layers=00000009 rdma=00000101 fb=bfb77000 pitch=00000780 cfg=000021ff screen=painted next=linux
```

`fb=0xbfb77000`、pitch 1920、OVL L0/L3 和格式字段与历史 LK 接管记录吻合。探针校验活动 scanout 后完成了对 framebuffer 的写入并继续启动 Android。用户随后现场确认面板画面正常显示。


## ARM32 Darwin 入口试验

`a1260-darwin-handoff.img` 沿用相同的 Fastboot、显示与 Android pstore 路径。它在 64 KiB 镜像前缀内加载随镜像生成的 ARMv7 Mach-O `MH_EXECUTE`，校验两个 segment 和 `LC_UNIXTHREAD` 入口、复制代码并清零 BSS。载荷经 `r0` 收到 HD2 布局的 312 字节 ARM32 `boot_args`（revision 1、version 2），校验内存、显示描述和初始页表区的对齐，再将 ADT 虚拟地址换算回物理地址，读取 `/chosen/boot-args` 与 `/chosen/memory-map`。退出状态写入同一个 ramoops 环形缓冲，随后回到 Android。

交接的受控窗口在探针前缀，Mach-O 虚拟入口为 `0x8100c000`，在本机映射为物理入口 `0x8000c000`。页表工作区已预留，当前试验保持 MMU 关闭。内置 Mach-O 是自有的 ARM32 入口校验程序。Legacy XNU 的构建、建立页表和异常环境仍是下一阶段。

```sh
python3 boot/probe/build.py --darwin-handoff --output a1260-darwin-handoff.img
python3 -B boot/probe/test_probe.py a1260-darwin-handoff.img --darwin-handoff
fastboot boot ./a1260-darwin-handoff.img
adb shell grep -a A1260-DARWIN /sys/fs/pstore/console-ramoops-0
```

可加 `--log-only` 构建跳过显示的 Darwin 试验镜像。两种配置均通过了 Unicorn 的载荷校验和非法段范围拒绝测试。

此镜像用 LLVM 的 ARM ELF 工具链生成自有的测试代码，再封装成 ARMv7 Mach-O。实测本机 LLVM 20 的 `ld64.lld -arch armv7` 拒绝 ARMv7。随后从固定的 cctools-port 构建出 ld64 957.1，并用它成功链接了独立的 32 位 ARMv7 Mach-O；该工具链已完成同一 HD2 源码树的 ARMPBA8 内核构建。参见 [XNU 整树构建](../../docs/xnu-baseline-comparison.md#xnu-整树构建)。[Apple Mach-O 结构定义](https://github.com/apple-oss-distributions/xnu/blob/xnu-2050.22.13/EXTERNAL_HEADERS/mach-o/loader.h) · [HD2 ARM32 boot_args](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/pexpert/pexpert/arm/boot.h#L33-L78)

2026-12-09 在 WT6580_WE_N 上临时启动该镜像，Fastboot 下载与执行均返回 `OKAY`。探针完成画屏，自有 ARMv7 Mach-O 返回 0，同一次 Android 启动的 `sys.boot_completed=1`。从 `/sys/fs/pstore/console-ramoops-0` 读回以下记录。

```text
A1260-DARWIN phase=enter entry=8000c000 args=8000e000 adt_va=8100e200 adt_len=00000134 video=bfb77000
A1260-DARWIN status=ok code=00000000 next=linux
```

## 完整 XNU 物理入口

`a1260-xnu-entry.img` 携带从 HD2 源码编译的完整 ARMv7 XNU Mach-O。入口检查点暂沿用 `DEVELOPMENT ARM ARMPBA8` 构建配置。它在 XNU 的 `_start` 校验 Cortex-A7、SVC 模式、MMU 和数据缓存状态、`boot_args` 版本、地址映射与 ADT 根节点。退出码 1 表示 CPU 启动状态不符，2 表示 CPU 型号不符，3 表示 `boot_args` 字段不符，4 表示 ADT 检查失败。检查结束后返回 Booter 并继续启动 Android。后续的 `arm_init` 和 MT6580 Platform Expert 需要单独实现和验证。

Booter 把 Mach-O 的 LZ4 块解压至 `0x89000000`，校验长度和 FNV-1a，再将 Mach-O 段复制至从 `0x88000000` 开始的内存窗口。它在写入前检查 LK FDT、静态保留区和 initrd 范围。试验期间启用指令缓存，MMU 与数据缓存保持关闭，回到 Linux 前恢复 LK 的 SCTLR。物理入口为 `0x880e38e0`，参数与最小 ADT 分别位于 `0x88e00000` 和 `0x88e00200`。镜像增加 4 MiB 前缀，总长 14,776,320 字节，保留逐字节一致的 Android zImage、DTB 和 ramdisk。[LZ4 块格式](https://github.com/lz4/lz4/blob/dev/doc/lz4_Block_format.md) · [FDT 内存保留表](https://devicetree-specification.readthedocs.io/en/latest/chapter5-flattened-format.html)

先在固定的 HD2 源码树上应用 [Linux 构建补丁](../../kernel/hd2-linux-build.patch) 与 [入口检查补丁](../../kernel/mt6580-entry.patch)。构建主机还需 `liblz4.so.1`。用脚本输出路径里的 `mach_kernel` 构建启动镜像。

```sh
A1260_XNU_ENTRY_CHECK=1 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-entry.img
python3 -B boot/probe/test_probe.py a1260-xnu-entry.img --xnu-entry --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-entry.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

Cortex-A7 模拟通过 LineageOS DTB 和 LK vendor DTB 的入口测试。模拟也验证了压缩载荷校验失败和静态内存保留区重叠时会跳过 XNU、继续启动原 Linux。打包脚本拒绝缺少可返回入口检查点的普通 ARMPBA8 内核。

2026-12-09 在 WT6580_WE_N 上用 Fastboot 临时启动。早期版本在校验完压缩数据后停在段装载。启用指令缓存、关闭编译器的非对齐访存并使用对齐的批量复制后，从同一次 Android 启动的 `pstore` 读回完整的 XNU 入口记录，随后确认 `sys.boot_completed=1`。

```text
A1260-XNU phase=load size=0067e1cc
A1260-XNU phase=parsed value=00000004
A1260-XNU phase=segment value=88001000
A1260-XNU phase=segment value=8854c000
A1260-XNU phase=segment value=885ce000
A1260-XNU phase=segment value=885d0000
A1260-XNU phase=args value=88e00000
A1260-XNU phase=enter entry=880e38e0 args=88e00000 adt_va=80e00200 adt_len=00000134 video=bfb77000
A1260-XNU status=ok code=00000000 next=linux
```

## XNU MMU 交接

`a1260-xnu-mmu.img` 用同一套装载器进入 XNU 的 `mmu_reinitialize` 和 `start_trampoline`。内核在物理地址 `0x88e04000` 清零并建立 16 KiB 一级短描述符页表，将 `0x80000000–0x80ffffff` 映射到 `0x88000000–0x88ffffff`。切换代码另有一段 1 MiB 恒等映射，供打开和关闭 MMU 时继续取指。试验路径用 Normal Non-cacheable RAM 属性，保持数据缓存关闭。[Cortex-A7 技术参考手册](https://documentation-service.arm.com/static/602cf701083323480d479d18#page=142) · [ARMv7-A 架构参考手册](https://documentation-service.arm.com/static/5f8daeb7f86e16515cdb8c4e#page=1322)

虚拟入口通过映射后的 `boot_args` 读取 ADT 根节点，并保存执行时的虚拟 PC、SCTLR、TTBR0 和 ADT 地址。它通过恒等映射关掉 MMU，恢复 SCTLR、TTBR0、TTBCR、DACR 和 Booter 栈。Booter 核对这些寄存器，再把结果写入 `pstore`。这个检查点在进入 `arm_init` 前返回。构建仍沿用 ARMPBA8 配置。

```sh
A1260_XNU_ENTRY_CHECK=2 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-mmu.img
python3 -B boot/probe/test_probe.py a1260-xnu-mmu.img --xnu-entry --expect-mmu --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-mmu.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

Cortex-A7 模拟验证了两种 DTB、页表中全部 4096 项、寄存器恢复，以及遇到 LK 长描述符模式时原样返回 Linux。

2026-12-09 在 WT6580_WE_N 上执行 `fastboot boot`，从同一次 Android 启动的 `/sys/fs/pstore/console-ramoops-0` 读回以下记录，并确认 `sys.boot_completed=1`。

```text
A1260-XNU phase=enter entry=880e38e0 args=88e00000 adt_va=80e00200 adt_len=00000134 video=bfb77000 mode=mmu
A1260-XNU phase=mmu va=800e3ad8 sctlr=00c5187b ttbr0=88e04000 adt_va=80e00200 restored=yes
A1260-XNU status=ok code=00000000 next=linux
```

## arm_init 和早期 Platform Expert

`a1260-xnu-arm-init.img` 从 XNU 的虚拟入口切到内核 `intstack`，调用真正的 `arm_init`。该检查点进入 `PE_init_platform(FALSE)`，通过 XNU 自带的 `DTInit`、`DTLookupEntry` 和 `DTGetProperty` 读取 ADT，确认 `/chosen/memory-map` 可访问并初始化 Platform Expert 的 timebase 元数据。检查点把栈地址和解析结果交回 Booter，再恢复 LK 状态并启动 Android。

Booter 从当前 LK 或 LineageOS FDT 提取并校验 ARM 定时器频率和 GIC 的前两段 `reg`，转换为 ADT 的 `/timer/clock-frequency` 和 `/interrupt-controller/reg`。A1260 的频率为 13 MHz，GIC distributor 和 CPU interface 基址分别为 `0x10211000`、`0x10212000`。这些值是设备树数据。计数器读数、GIC MMIO、中断和线程初始化留给后续检查点。该构建仍使用 ARMPBA8 配置，Platform Expert 的早期输出走内存检查点。[MT6580 板级资料](../../docs/mt6580-hardware-inventory.md)

```sh
A1260_XNU_ENTRY_CHECK=3 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-arm-init.img
python3 -B boot/probe/test_probe.py a1260-xnu-arm-init.img --xnu-entry --expect-arm-init --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-arm-init.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

`phase=arm_init result=00000003` 表示 Platform Expert 的早期 ADT 初始化完成并读回指定节点。Cortex-A7 模拟分别通过 LK 与 LineageOS DTB，并验证了错误的定时器频率会在调用 XNU 前被拒绝。

2026-12-09 在 WT6580_WE_N 上用 Fastboot 临时启动该镜像。同一次启动的 Android `pstore` 读回以下记录，随后确认 `sys.boot_completed=1`。

```text
A1260-XNU phase=mmu va=800e3ad8 sctlr=00c5187b ttbr0=88e04000 adt_va=80e00200 restored=yes
A1260-XNU phase=arm_init result=00000003 stack_va=8056f678 timer_hz=00c65d40 gicd=10211000 gicc=10212000
A1260-XNU status=ok code=00000000 next=linux
```

## GPT 计数和 GIC 自发中断

`a1260-xnu-hardware.img` 从 XNU 虚拟地址读取 Cortex-A7 的 `CNTFRQ`、两次 `CNTPCT`、`CNTP_CTL` 和 GIC 状态。GIC 窗口为只读的 Device 映射。临时 VBAR 给不支持的读取提供同步异常恢复，结束后恢复 VBAR。WT6580_WE_N 实测 LK 交接时 `CNTFRQ=0`，两次 `CNTPCT` 也均为 0。GIC distributor 和 CPU interface 已启用，`GICC_HPPIR=1023`。该镜像因计数未推进返回代码 `0x0b`，随后 Android 完成启动。[Cortex-A7 定时器寄存器](https://documentation-service.arm.com/static/602cf701083323480d479d18%3Ftoken%3D#page=198) · [GICv2 架构参考](https://documentation-service.arm.com/static/5f8ff196f86e16515cdbf969?token=#page=75)

`a1260-xnu-irq.img` 额外从只读 GPT 窗口获取 GPT4 和 GPT6 的控制、时钟及两次计数。它在 CPU IRQ/FIQ 保持屏蔽时检查 GIC 的优先级和挂起状态，然后通过 `GICD_SGIR` 将 SGI15 发给发起请求的 CPU。轮询 `GICC_HPPIR` 看到 ID 15 后才读 `GICC_IAR`，接着写回同一个 token 到 `GICC_EOIR`。Booter 记录 pending、IAR、active 和结束后的状态。超时后只撤回当前 CPU 发出的 SGI15。这验证了 GIC 的应答链路，CPU IRQ 异常入口和定时器 PPI 仍待实测。[MT6580 板级资料](../../docs/mt6580-hardware-inventory.md) · [GIC CPU 接口寄存器](https://documentation-service.arm.com/static/5f0434f6cafe527e86f5d6ce#page=40)

```sh
A1260_XNU_ENTRY_CHECK=5 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-irq.img
python3 -B boot/probe/test_probe.py a1260-xnu-irq.img --xnu-entry --expect-irq --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-irq.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

Cortex-A7 模拟验证了页表属性、VBAR 恢复、GPT4 计数、SGI 请求及一次 EOI。也覆盖了优先级被屏蔽时跳过 GIC 写入，以及超时后只撤回自身挂起位。上述只读排查镜像使用 `A1260_XNU_ENTRY_CHECK=4` 构建，可用 `--expect-hardware` 运行模拟。

2026-12-09 在 WT6580_WE_N 上读取到 LK 已将 GPT4 配置为自由运行，时钟选择为 13 MHz、分频 1。一次采样中 GPT4 推进 `0x31ab` ticks，GPT6 与 ARM 通用物理计数器均未推进。SGI15 到达当前 CPU 接口并取得 `IAR=0x0000000f`，EOI 后该 SGI 的 active 和 pending 均清除。同一次 Android 启动确认 `sys.boot_completed=1`，`pstore` 读回如下。[GPT 时钟源和分频](https://github.com/FuQuan233/android_kernel_aic_a1260/blob/4a55151a0c259c15c991f9f3268f50b5537f6e84/drivers/clocksource/timer-mediatek.c)

```text
A1260-XNU phase=gpt fault=00000000 ctl4=00000031 clk4=00000000 first4=15b845fe delta4=000031ab ctl6=00000000 clk6=00000000 first6=00000000 delta6=00000000 advancing=yes
A1260-XNU phase=sgi result=00000005 target=00000001 priority=000000a0 command=0200000f pending=0000000f iar=0000000f active=00008000 active_after=00000000 pending_before=00000000 pending_after=00000000
A1260-XNU status=ok code=00000000 next=linux
```

## CPU IRQ 异常与定时器硬件中断

`a1260-xnu-cpu-irq.img` 在 XNU 的虚拟地址空间安装临时异常向量，短暂打开 CPU IRQ。SGI15 先走一遍 IRQ 模式、GICC 应答、EOI 和异常返回。随后使用空闲的 GPT6，请求 13 MHz 下的一次 1 ms 定时。GPT 经 SYSIRQ 和 GIC SPI 92 送达 CPU，对应 INTID 124。异常处理先检查 GPT 的源状态，再清 GPT6 状态并写 EOI。返回前核对 GPT6、SYSIRQ 和 GIC 配置的恢复结果，并恢复 VBAR、IRQ 模式的 LR/SPSR 和 Linux 启动状态。[ARMv7-A 异常返回](https://documentation-service.arm.com/static/5f8daeb7f86e16515cdb8c4e#page=1220) · [GICv2 EOI](https://documentation-service.arm.com/static/5f8ff21df86e16515cdbfafe?token=#page=136) · [MT6580 板级资料](../../docs/mt6580-hardware-inventory.md)

真机上，LK 已使能 GPT5，且 GPT5 在共享 SPI 上已有挂起。将 GPT 中断掩码切到 GPT6 后，GIC 仍报告 SPI 92 挂起。试验恢复了原有 GPT 中断掩码和挂起状态，转入 ARM 物理定时器测试。GPT6 按 AIC 的 Linux 板级初始化方式短暂自由运行，为 ARM 通用计数器供钟。XNU 观测到 `CNTPCT` 推进后设置 `CNTP_CVAL`，再根据 GIC 挂起位选择 PPI。异常处理先屏蔽物理定时器，再写 EOI。返回前恢复比较值、控制寄存器和 GPT6 配置。[AIC 的 GPT6 供钟实现](https://github.com/FuQuan233/android_kernel_aic_a1260/blob/4a55151a0c259c15c991f9f3268f50b5537f6e84/arch/arm/mach-mediatek/mediatek.c)

```sh
A1260_XNU_ENTRY_CHECK=6 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-cpu-irq.img
python3 -B boot/probe/test_probe.py a1260-xnu-cpu-irq.img --xnu-entry --expect-cpu-irq --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-cpu-irq.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

Cortex-A7 模拟在设备模型置位后注入 IRQ，执行 XNU 的 ARM 异常向量和处理代码，验证两种 DTB、GPT 清源先于 EOI，以及 GPT5 挂起状态在 GPT6 成功或超时后均保留。也覆盖了共享 SPI 忙时切换到物理定时器 PPI 的路径。

2026-12-09 在 WT6580_WE_N 上用 Fastboot 临时启动该镜像。CPU 在 IRQ 模式下收到了 SGI15 和物理定时器 PPI 13，对应 INTID 29。同一次 Android 启动确认 `sys.boot_completed=1`，`pstore` 读回以下记录。

```text
A1260-XNU phase=cpu-irq source=sgi15 cpsr=000001d2 spsr=00000153 resume=800e3e44 pending=0000000f iar=0000000f
A1260-XNU phase=gpt6-restore stage=00000002 status=00000000 pending=10000000 active=00000000 restored=yes
A1260-XNU phase=cpu-irq source=arm-timer cpsr=800001d2 spsr=80000153 resume=800e3e44 pending=0000001d iar=0000001d source_status=00000005
A1260-XNU phase=arm-timer-restore stage=00000004 counter_delta=00000010 pending=20000000 restored=yes
A1260-XNU status=ok code=00000000 next=linux
```

## MT6580 Platform Expert 时钟

`a1260-xnu-platform-clock.img` 由 ADT 的 `aic,a1260` 选择 MT6580 Platform Expert 后端。它沿用已验证的 GPT6 供钟和 INTID 29，通过 `pe_arm_init_interrupts`、`pe_arm_init_timebase`、`pe_arm_get_timebase` 和 `pe_arm_set_timer_enabled` 初始化计数并依次设定两次单次事件。IRQ 入口切到内核 IRQ 栈，经 `pe_arm_dispatch_interrupt` 进入 MT6580 的 C 处理函数，读取完整 IAR token，屏蔽定时器后写回 EOI。测试回调记录两次事件，结束后恢复 LK 的硬件状态。

```sh
A1260_XNU_ENTRY_CHECK=7 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-platform-clock.img
python3 -B boot/probe/test_probe.py a1260-xnu-platform-clock.img --xnu-entry --expect-platform-clock --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-platform-clock.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

该镜像仍使用 ARMPBA8 的 ARMv7 构建配置。测试在早期页表下运行，使用临时 IRQ 向量和测试回调。正式启动路径的 `ml_io_map`、`rtclock_intr` 与调度器联动仍需在 VM 初始化后实测。

2026-12-09 在 WT6580_WE_N 上临时启动，`pstore` 记录了两次独立的 INTID 29。驱动在两个截止时间内共读到 26,396 个计数，约 2.03 ms。寄存器恢复后返回 Android，同一次启动确认 `sys.boot_completed=1`。

```text
A1260-XNU phase=cpu-irq source=platform-timer-1 cpsr=200001d2 spsr=20000153 resume=800e3e58 pending=0000001d iar=0000001d source_status=00000005
A1260-XNU phase=cpu-irq source=platform-timer-2 cpsr=200001d2 spsr=20000153 resume=800e3e58 pending=0000001d iar=0000001d source_status=00000005
A1260-XNU phase=platform-clock stage=00000004 callbacks=00000002 ticks=0000671c hz=00c65d40 restored=yes
A1260-XNU status=ok code=00000000 next=linux
```

## XNU arm_vm_init 和内核 pmap

`a1260-xnu-vm.img` 运行正常的 CPU、thread 和 processor bootstrap，再调用 `arm_vm_init`。在已校验的 16 MiB 内核内存窗口中，Booter 把 `boot_args` 放到物理地址 `0x88800000`，给新页表和物理页分配留出空间。XNU 建立自己的 L1/L2 表，将 TTBR0 和 TTBR1 切到 `0x88808000`，设置 `TTBCR.N=2`，然后从高向量页读回 `Scolecit`。[ARMv7-A TTBR 选择规则](https://documentation-service.arm.com/static/5f8daeb7f86e16515cdb8c4e#page=1327)

检查点通过 `pmap_next_page` 分配一页，从线性虚拟地址读写该页，并用 `pmap_extract` 核对物理地址。随后通过 `ml_io_map` 建立 GPT 的设备映射并读取 GPT4 控制寄存器。MMU 保持开启直到验证结束，数据缓存保持关闭。返回 Linux 前切回 Booter 页表，恢复原 SCTLR、TTBR0、TTBR1、TTBCR、DACR 和 VBAR。模式仍沿用 ARMPBA8 构建配置。

```sh
A1260_XNU_ENTRY_CHECK=8 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-vm.img
python3 -B boot/probe/test_probe.py a1260-xnu-vm.img --xnu-entry --expect-vm --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-vm.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

最终镜像用 Fastboot 在 WT6580_WE_N 上临时启动。`pstore` 验证了内核 pmap、页分配和新设备映射，同一次 Android 启动确认 `sys.boot_completed=1`。Cortex-A7 模拟也向 GPT 读取注入数据中止，验证了异常记录、CPSR 恢复和返回 Linux。此阶段的分配器为早期 pmap，Mach 的 `vm_page` 回收路径和完整调度启动仍待验证。

```text
A1260-XNU phase=vm stage=00000009 ttbr0=88808000 ttbr1=88808000 ttbcr=00000002 first=88914000 end=89000000
A1260-XNU phase=pmap pa=88914000 va=80914000 extract=88914000 word=41313236 free_before=000006ec free_after=000006eb gpt_va=c0001000 gpt_control=00000031
A1260-XNU vm-log lowGlo verification string: Scolecit
A1260-XNU status=ok code=00000000 next=linux
```

## XNU Mach VM 和 kernel_map

`a1260-xnu-mach-vm.img` 将 XNU 的内存窗口扩到 `0x88000000–0x89ffffff`。Booter 按 LK 的 FDT 校验整个 32 MiB 区间。复制 Mach-O 段后，窗口的后 16 MiB 从解压缓冲区转交给 XNU。

ARM 内核页表就绪后，检查点依次调用 `kernel_early_bootstrap`、`vm_mem_bootstrap` 和 `vm_mem_init`。pmap 的 PV 哈希表和锁表现在从对应的哈希区分配定位。检查点通过 `kernel_map` 分配连续的两页虚拟地址，在两页分别写入并读回不同标记，用 `pmap_extract` 核对两个物理页。调用 `kmem_free` 后检查两页的映射已撤销，并记录物理空闲页数。

```sh
A1260_XNU_ENTRY_CHECK=9 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-mach-vm.img
python3 -B boot/probe/test_probe.py a1260-xnu-mach-vm.img --xnu-entry --expect-mach-vm --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-mach-vm.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

Cortex-A7 模拟核对了撤销映射、释放两页、异常恢复，以及 FDT 保留区与扩容窗口重叠时拒绝运行。相同镜像在 WT6580_WE_N 上经 Fastboot 临时启动，Android 的 `pstore` 读回以下结果。两个物理页的映射消失，物理空闲页数从 `0x1612` 增到 `0x1614`。同一次 Android 启动确认 `sys.boot_completed=1`。调度器和 VM 初始化后的时钟联动属于后续检查点。

```text
A1260-XNU vm-log vm_mem_bootstrap: done
A1260-XNU phase=mach-vm stage=00000006 alloc=00000000 va=c18f1000 pa0=889e2000 pa1=889e1000 word0=41313236 word1=4d414348
A1260-XNU phase=mach-vm-free pa0=00000000 pa1=00000000 free_before=00001612 free_allocated=00001612 free_released=00001614
A1260-XNU status=ok code=00000000 next=linux
```

## XNU 单核调度

`a1260-xnu-scheduler.img` 经 MT6580 Platform Expert 进入正常的 `machine_startup` 和 `kernel_bootstrap`。初始化 Mach VM、调度器、IPC、时钟和线程。ARM 的 `machine_load_context` 切换到新分配的内核栈，随后 `sched_startup` 运行调度维护线程并切回启动线程。检查点用 `current_thread()` 记录三个位置，核对启动和恢复地址相同、维护线程地址不同。

启动线程在新栈上通过 `mach_absolute_time()` 读到递增的时基。GPT6 只在空闲时临时打开，为 Cortex-A7 的物理计数器提供 13 MHz 时钟。此模式保持定时器中断关闭，返回 Linux 前恢复 GPT6、比较寄存器、定时器控制寄存器和 ARM 线程上下文寄存器。数据缓存和 VFP 初始化留到后续阶段。

```sh
A1260_XNU_ENTRY_CHECK=10 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-scheduler.img
python3 -B boot/probe/test_probe.py a1260-xnu-scheduler.img --xnu-entry --expect-scheduler --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-scheduler.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

Cortex-A7 模拟验证了调度往返、GPT6 占用时的 panic 回退、异常恢复和重叠内存拒绝。同一镜像在 A1260 上临时启动，Android 的 `pstore` 读回以下结果。该次 Android 启动确认 `sys.boot_completed=1`。

```text
A1260-XNU phase=scheduler stage=00000008 thread=c0108a20 stack=c21f8000 sp=c21fbf88 processor=80599000 state=00000006 elapsed_ns=00006b92 timer_hz=00c65d40 restored=00000001 panic_caller=00000000
A1260-XNU phase=thread-switch from=c0108a20 maintenance=c0108000 resumed=c0108a20
A1260-XNU status=ok code=00000000 next=linux
```

## XNU 硬件定时唤醒

`a1260-xnu-timed-wait.img` 在单核调度检查点之后为当前线程安排 2 ms 和 5 ms 两次限时等待。MT6580 把 Mach 的纳秒截止时间换算成 Cortex-A7 计数器的刻度，启用 GIC PPI 29。IRQ 进入 XNU 的 `fleh_irq`，经 Platform Expert 和 `rtclock_intr` 处理。每次唤醒都检查实际用时、`THREAD_TIMED_OUT` 和中断发生时的线程地址。另一个可运行的内核线程为无 IRQ 的情况提供有界退出。

开放 PPI 后重新装入启动阶段已经排队的最早截止时间。临时向量保留同步异常回退入口，并把 IRQ 交给原有内核分发。退出前恢复 GPT6、物理定时器和 PPI 的使能及优先级。

```sh
A1260_XNU_ENTRY_CHECK=11 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-timed-wait.img
python3 -B boot/probe/test_probe.py a1260-xnu-timed-wait.img --xnu-entry --expect-timed-wait --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-timed-wait.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

模拟检查覆盖两次限时唤醒、丢失 IRQ 的超时回退、已被占用的 GPT6，以及向量异常回退。模拟结果的微秒数受宿主机执行速度影响。

A1260 真机通过 Fastboot 临时启动。同一次 Android 启动的 `pstore` 显示，两次等待实际分别用了约 2.76 ms 和 6.10 ms，各收到一次 PPI 29，中断发生在另一个内核线程。测试结束时恢复了定时器与 GIC，随后 Android 报告 `sys.boot_completed=1`。

```text
A1260-XNU phase=timed-wait stage=00000004 watchdog=c010ca20 timeout=00000000 gic_restored=00000001
A1260-XNU phase=timer-wakeup sample=00000001 deadline_ns=001e8480 elapsed_ns=002a0aec result=00000001 irqs=00000001 iar=0000001d pc=800e6fe0 cpsr=a0000153 irq_thread=c010ca20
A1260-XNU phase=timer-wakeup sample=00000002 deadline_ns=004c4b40 elapsed_ns=005d15ed result=00000001 irqs=00000001 iar=0000001d pc=800e6f44 cpsr=80000153 irq_thread=c010ca20
A1260-XNU status=ok code=00000000 next=linux
```

## XNU IOKit 平台初始化

`a1260-xnu-iokit.img` 继续运行原有内核启动线程，初始化线程回收、线程回调、Mach 设备服务、C++ 运行时和 IOKit。I/O Catalogue 按 `aic,a1260` 匹配内建 `AppleARMPE`。检查点使用同步匹配，随后核对 `IOPlatformExpertDevice` 已接入 Service 平面，以及 `timer` 和 `interrupt-controller` 作为该平台的子服务发布。

Booter 在 ADT 中为 GIC 写入两段基址和长度。检查点经 IOKit 地址解析取得两个 4 KiB 的 `IODeviceMemory`，并核对设备树中的 13 MHz 定时器频率。显示仍由 LK 保持扫描输出。此检查点停在进入 BSD 初始引导之前。

```sh
A1260_XNU_ENTRY_CHECK=12 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --hold-loops 0 --output a1260-xnu-iokit.img
python3 -B boot/probe/test_probe.py a1260-xnu-iokit.img --xnu-entry --expect-iokit --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-iokit.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

Cortex-A7 模拟验证了平台匹配、设备发布、GIC 资源解析和异常回退。模拟器根据执行的基本块推进 IOKit 阶段的计数器，并在 MMU 关闭后的物理 Linux 入口结束执行。

同一镜像在 A1260 真机临时启动，从 Android 的 `pstore` 读回平台和资源记录。同一次启动确认 `sys.boot_completed=1`。

```text
A1260-XNU phase=iokit stage=0000000a registry=c0107f80 service_root=c0104d80 platform=c00c1c00 timer=c0104400 interrupt_controller=c0104380
A1260-XNU phase=iokit-resources timer_hz=00c65d40 gicd=10211000 gicc=10212000 gic_restored=00000001
A1260-XNU status=ok code=00000000 next=linux
```

## XNU BSD 与只读 HFS+ 根卷

`a1260-xnu-bsd-root.img` 在 IOKit 初始化后继续执行 BSD 引导。Booter 将 1 MiB HFS+ 镜像放到物理地址 `0x88700000`，在 ADT 的 `/chosen/memory-map` 发布 `RAMDisk`，并指定 `rd=md0`。BSD 使用原有内存块设备和 VFS 路径只读挂载 HFS+，取得根 vnode 后读取 `/a1260-probe` 并核对 15 字节内容。测试卷可用脚本生成，写入内容后会调用 `fsck.hfsplus -fn`。卷头与目录记录使用 Apple 的 HFS+ 格式定义。[Apple HFS+ 格式定义](https://github.com/apple-oss-distributions/hfs/blob/main/core/hfs_format.h)

32 MiB 的实验内存窗口使用 `ncl=516`，为 BSD 初始化保留足够的 4 KiB 网络缓冲。内核保留 LK 开启的 ARM 对齐检查，BSD 模式使用 `-mno-unaligned-access` 编译，commpage 的 CPU 数量检查按字节读取。内核缓存层在桶关闭时直接释放到底层 slab，避免交换空桶导致 BSD 初始化停滞。

```sh
python3 -B boot/probe/make_rootfs.py a1260-root.hfs
A1260_XNU_ENTRY_CHECK=13 bash kernel/build-arm32-xnu.sh
python3 boot/probe/build.py --xnu-entry /path/to/mach_kernel --xnu-rootfs a1260-root.hfs --hold-loops 0 --output a1260-xnu-bsd-root.img
python3 -B boot/probe/test_probe.py a1260-xnu-bsd-root.img --xnu-entry --expect-bsd-root --vendor-dtb /tmp/a1260-vendor.dtb
fastboot boot a1260-xnu-bsd-root.img
adb shell grep -a A1260-XNU /sys/fs/pstore/console-ramoops-0
```

A1260 真机通过 Fastboot 临时启动后，Android pstore 记录了只读挂载、读取和校验结果。`device=02000000` 对应 `md0`，`flags` 的最低位是 `MNT_RDONLY`。同一轮实验回到 Android，boot ID 为 `c4278d53-40f0-4341-aa42-0367fd611f6a`。

```text
A1260-XNU phase=bsd-root stage=00000007 device=02000000 flags=0400d001 mount_error=00000000 lookup_error=00000000 read_error=00000000 bytes=0000000f hash=d0c70618
A1260-XNU status=ok code=00000000 next=linux
```

模式 13 在执行 PID 1 前结束，实验文件系统只存在于 RAM。

## XNU 静态 ARMv7 PID 1 探针

模式 14 在只读根卷检查通过后启用 XNU 原生异常向量，从 `init=/a1260-init` 走 BSD 的 PID 1 和 Mach-O 加载路径。探针检查初始栈上的参数数量，通过 BSD `getpid` 验证 PID，并经 `exit` 传回检查值 `0x1260`。内核在测试进程的 `exit` 入口记录用户态 CPSR 和 PC，随后回到 Linux。

`pid1.S` 以 ARMv7 iOS 6.0 为目标汇编，由内核构建使用的 ld64 以 `-arch armv7 -iphoneos_version_min 6.0 -static -Z -e _start` 链接。用 `make_rootfs.py --pid1 /path/to/a1260-init a1260-pid1.hfs` 将探针放入 HFS+ 卷。内核构建使用 `A1260_XNU_ENTRY_CHECK=14`，Booter 打包使用 `--xnu-rootfs a1260-pid1.hfs`，模拟器用 `--xnu-entry --expect-pid1`。

模式 14 使用 `keepsyms=1` 保留内核符号段。基于尾号 `2401` 的原 Android 启动镜像打包后，模拟器使用该机运行时设备树复现了 PID 1 的用户态与系统调用往返。

```text
A1260-XNU phase=pid1 stage=00000005 exec_error=00000000 pid=00000001 exit_value=00001260 pc=00001ffc cpsr=40000010
A1260-XNU status=ok code=00000000 next=linux
```

### 尾号 2401 的 Windows 真机记录

| 镜像 SHA-256 | 回退 Android 的 boot ID | pstore 结果 |
| --- | --- | --- |
| `b88dc25a455155044a55d2c5590667fd5463219d5eeb0a17560fd4b3845ccf0f` | `9577a0e8-4ff7-4084-a595-cd2ec2e76a06` | HFS+ 只读根卷和标记文件校验通过。PID 1 在 `execve` 内触发 10 秒看门狗，随后 Android 完成开机。 |
| `ab94520b896aeff3434cf6a854115a91518fe91e964d0202c7c51aa67f2b8c2a` | `9ba7dd1d-3c27-4c80-bd45-3faf118dddaa` | Mach-O 加载器返回，超时发生在填入初始用户栈之前。Android 完成开机。 |
| `f1a77876f8ec2079795ff7cc32379f12f3799291e9a2b29c04bcdecad51e1209` | `316ecaaa-4205-4f00-9a18-733e057c8d35` | 超时收窄至 `vm_map_exec` 的 commpage 或共享区映射。Android 完成开机。 |
| `17ac34013da3277528c97d881b524d0d57c795af225687fe45dcba8d431cfe89` | `bed6038e-e230-436a-acb4-65bd7bd5e52e` | 安装 commpage 时触发 `hw_lock_lock`，随后 Android 完成开机。 |
| `8efe612300234b66482246e102ce0e1a4968f5d59f54336af0883460b12ab882` | `df0a6cef-6ccb-42da-822b-85ae64fc36b0` | commpage 的 Mach 内存条目锁值为零。随后读写锁的 interlock 路径报告 `hw_lock_lock` 异常，调用点落在 `lck_rw_ilk_lock`，Android 完成开机。 |
| `02e6cdeaeac6f85d946f016f78dfb072c26e2119c32f70d6a2bed935f971b318` | `5b132ae3-2543-4823-8dcf-583b1b976aa0` | 子映射的读写锁已取得。随后异常访问使用了同一结构偏移 8 字节处的保留字段。Android 完成开机。 |
| `018e53b391f22cdd3cd5f36f993edb4f637967130b58b09d4434f0d6ba81a31d` | `09d3f082-54f1-4b46-9c60-b296d005b163` | 子映射修正后，ARMv7 静态 Mach-O 在真机作为 PID 1 进入用户态，通过 `getpid` 和 `exit` 检查，再回到 Android。 |

日志是在 Windows ADB 中从同一次 Android 启动的 `/sys/fs/pstore/console-ramoops` 读取，完整记录保存在本地工作目录的 `work/a1260-windows-A12601A183202401/pid1-hardware-windows-fastboot-*.txt`。真机启动使用 RAM 根卷和 Windows Fastboot 的临时启动接口。

首次异常由 `vm_map_enter` 的驻留页快速路径触发。它把 commpage 子映射传给只处理 `vm_object` 的 `vm_map_pmap_enter`，使其将子映射偏移 8 字节处当作对象锁。修正后，子映射使用正常的 pmap 嵌套及缺页路径。与真机运行完全相同的镜像使用 `2401` 的运行时设备树在模拟器复跑也通过。 [2401 真机镜像](../../a1260-2401-xnu-pid1.img)

## ARMv7 Mach-O 动态装载器交接

`a1260-xnu-dylinker.img` 使用模式 14。根卷包含 `/a1260-init` 和 `/a1260-dyld`。XNU 根据 `LC_LOAD_DYLINKER` 映射自有 ARMv7 解释器，在初始栈上提供主程序的 Mach-O 头指针。解释器读取主程序的 `LC_UNIXTHREAD` 入口，设置交接标记并跳转。PID 1 核对标记、`argc` 和 `getpid()` 后调用 `exit(0x1260)`。

用上节的 ARMv7 工具链构建探针。主程序的 `pid1.S` 加 `-DA1260_DYLD_PROBE` 汇编，再按静态探针的参数链接。解释器的 `pid1_dyld.S` 用相同目标汇编，链接时设置 `LD_DYLD_PATH=/a1260-dyld`，并给 ld64 传入 `-arch armv7 -iphoneos_version_min 6.0 -dylinker -image_base 0x1e000000 -Z -e _start`。传给 `make_rootfs.py --pid1 <主程序> --dylinker <解释器> a1260-dylinker.hfs` 后，工具把探针的 `LC_UUID` 槽用于等长的 `LC_LOAD_DYLINKER`，保留其他命令及各段偏移。用 `test_probe.py <镜像> --xnu-entry --expect-dylinker` 验证。

尾号 `2401` 通过 Windows Fastboot 临时启动 SHA-256 为 `b2399774e8f53e64fd27bc1479bef4bdd1c9c32e4d1796ea2c1e6a3ecc9abf30` 的镜像。回退到 Android 后的 boot ID 为 `f0d500c8-cb15-4f37-a7d8-c92975ebf204`，`sys.boot_completed=1`。共享缓存、符号绑定和原版 dyld 仍待验证。[2401 动态装载镜像](../../a1260-2401-xnu-dylinker.img)

```text
A1260-XNU vm-log PID 1 dylinker: entry 1e0fb000 main header 1000
A1260-XNU vm-log PID 1 abort: reason 4 pc 1e0fb004 far 1000 fsr 5 cpsr 10
A1260-XNU phase=pid1 stage=00000005 exec_error=00000000 pid=00000001 exit_value=00001260 pc=00001ffc cpsr=40000010
A1260-XNU status=ok code=00000000 next=linux
```

中间一条是解释器在用户态首次读取主程序头时的缺页记录。XNU 处理缺页后，探针继续运行并完成交接。

## 10B329 原版 launchd 与实时 pstore

给 `make_rootfs.py` 传入 `--stock-root <解包后的系统目录>`，可把原版的 `/sbin/launchd` 和 `/usr/lib/dyld` 放入 1 MiB 的只读 HFS+ RAM 根卷。生成器保留两个 Mach-O 的字节内容并调用 `fsck.hfsplus -fn` 检查卷。将根卷和模式 14 的内核交给 `build.py --xnu-entry <内核> --xnu-rootfs <根卷> --launchd-probe --log-only --hold-loops 0`。完整共享缓存约 233 MiB，当前调试卷只用于验证内核到原版 dyld 的启动路径。[固件与 ABI 记录](../../docs/ios613-userland-compatibility.md)

Booter 确认设备树中的 Android console 预留区后传入 `a1260_live_log=1`。XNU 在 IOKit 启动前映射物理地址 `0x83fbf000` 的 64 KiB，无缓存地追加 `A1260-XNU live` 记录。Android 开机后通过 Windows ADB 从 `/sys/fs/pstore/console-ramoops` 读出。即使 XNU 在返回 Booter 之前进入看门狗重启，也能保留已经提交的日志。

尾号 `2401` 使用 Windows Fastboot 临时启动，SHA-256 为 `044e1c527f83b6580acdb700cf08a84525c0a1bae0752b64f0247ac817560d50`。XNU 完成 Mach-O、commpage 和共享区的初始化，进入了原版 dyld 的 ARM 和 Thumb 用户态指令。随后记录 `Debugger called: <fatal exception>`，Android 经看门狗重启并报告 `sys.boot_completed=1`，boot ID 为 `9f41e016-5022-4847-a74a-72ed0a4c8a6c`。原始日志保存在 `work/a1260-windows-A12601A183202401/launchd-pstore-hardware-windows-fastboot.txt`。

```text
A1260-XNU live persistent console enabled
A1260-XNU live PID 1 dylinker: entry 2fe63028 main header 63000
A1260-XNU live PID 1 abort: reason 3 pc 2fe78258 far 2fe78258 fsr 7 cpsr 60000010
A1260-XNU live PID 1 abort: reason 4 pc 2fe631bc far 2fead004 fsr 7 cpsr 80000030
A1260-XNU live Debugger called: <fatal exception>
```

加入致命异常上下文后，第二轮记录 `FSR=1`。减去 dyld 的加载偏移，指令回到 `_OSAtomicCompareAndSwapPtrBarrier` 的 `0x2fe1657c`，执行 `ldr.w r12, [pc, #18]` 时访问了非 4 字节对齐的 `0x2fe16592`。原版 dyld 由 XNU 的常规 ARMv7 启动配置运行，该配置清除 `SCTLR.A`。A1260 的检查点此前沿用了 LK 的对齐检查，在切换到原生用户异常向量时同步采用该配置后，真机不再在这条指令处进入致命异常处理，进入 10 秒 PID 1 检查点超时后正常回到 Android。返回 Booter 的路径恢复 LK 的原始 SCTLR。自制解释器的 Cortex-A7 回归仍通过。

| 镜像 SHA-256 | 回退 Android 的 boot ID | Windows ADB 日志 |
| --- | --- | --- |
| `cc0fd53ad2e11eebce0cf63d9be8542a3cb4b4cd1ef24a919ccd287a3c2d936f` | `028e0f8c-61d4-46f6-860b-68571b90086b` | `launchd-pstore-fatal-hardware-windows-fastboot.txt` |
| `8c59ad2d1dc13438d1d62c62e9bee7a410a2f21bc6fd4e3d422f093ccd880121` | `6bddbe59-81c3-43e1-8ef3-9374d64e7215` | `launchd-pstore-align-hardware-windows-fastboot.txt` |
| `95173f6e2f6a4cc708c0d24a220cd9cb94abdc8176b3711bf651cdf87766a814` | `fbe5aad4-48e6-4a5b-b1ab-ad0aa59f5fd7` | `launchd-pstore-irq-hardware-windows-fastboot.txt` |
| `7d5f08bf3c1d1efa47b62dda706849718fc33d22019b67c40edc89956c800465` | `216dad39-5a11-4d3a-a88d-e3bae6d796a4` | `launchd-pstore-vmfault-hardware-windows-fastboot.txt` |
| `be73db6747cf3150c5fea19d36f286be9482a635add7172ba7cbbc34127f9c30` | `e1bb69f4-00a2-42ee-9afd-0e149e898a66` | `launchd-pstore-ios6-commpage-hardware-windows-fastboot.txt` |
| `271e826e9296c9f4d6f44a5a82c1167a61847bf21bae8fa5df4080fbbbd31017` | `9601f73e-22ed-4c21-ab8a-6be11343038e` | `launchd-pstore-dyld-error-hardware-windows-fastboot.txt` |
| `8b90ea73d5b3a21fc2a8aa97d7f034c41d5d1978fe266bfd43004c19364aff98` | `ac745048-f1f3-4792-83ac-cb864b2d627b` | `launchd-pstore-vmalloc-hardware-windows-fastboot.txt` |

对齐修正后的重复缺页是同一函数的下一条指令。它读取地址 `0xffff1020` 的 CPU 能力字，原有映射缺失，`vm_fault` 返回 `KERN_INVALID_ADDRESS`。模式 14 现在额外把内核的同一份 commpage 数据映射到 `0xffff1000`，页表允许用户只读并禁止执行。CPU 能力字保留在页内偏移 `0x20`。

真机复测时 `0xffff1020` 的缺页消失。PID 1 的最后一次 IRQ 在 `sleh_undef` 即将分发用户态异常时取样，同轮 Cortex-A7 自制解释器回归通过。这一版在 10 秒观察窗口结束后回到 Android。

在原版 dyld 的终止指令处，通过 `dyld_all_image_infos.errorMessage` 读到 `throwf, out of memory error`。该分支在 dyld 无法分配或复制诊断字符串时使用。10B329 的 Mach trap `-10` 用五个 32 位字传递目标 task、用户地址指针、长度低字、长度高字和分配标志。模式 14 改用仓库现有的五字参数解码和 64 位地址回写。

同一块 `2401` 上，原版 dyld 通过此 trap 分配 4 KiB 后打印了真实的加载错误。调试根卷只有两个原版 Mach-O，`libbsm.0.dylib` 位于尚待接入的共享缓存。Android 在同一轮测试回退后报告 `sys.boot_completed=1`。

```text
A1260-XNU live ARMv7 vm_allocate: size 0:1000 flags 1 result 0 address 125000
A1260-XNU live PID 1 dyld error: Library not loaded: /usr/lib/libbsm.0.dylib   Referenced from: /sbin/launchd   Reason: image not found
```

在主机上运行 `make_rootfs.py --stock-root <解包后的系统目录> --with-shared-cache <输出.hfs>` 可生成含原版共享缓存的 288 MiB HFS+ 测试卷。该卷通过 `fsck.hfsplus -fn`，从卷内复算的缓存 SHA-256 与原版一致。下面的 gzip 真机测试使用了先前生成的 320 MiB 卷。

## 经 Android initrd 传输压缩根卷

用 `gzip -1 -n -c <输出.hfs>` 压缩根卷。给 `build.py` 传入 `--rootfs-transport <根卷.hfs.gz> --log-only --hold-loops 0` 可做独立传输检查，检查后由同一镜像的 Linux 启动 Android。该选项将 gzip 卷附在原 Android initrd 后，LK 按引导头写入物理地址 `0x90000000`。Booter 校验由 LK 填入设备树的实际边界，并读取 gzip 头尾。然后把 `linux,initrd-end` 恢复至原 Android initrd 末尾。临时启动镜像上限为 128 MiB。

| 2401 临时启动镜像 SHA-256 | Android boot ID | pstore 结果 |
| --- | --- | --- |
| `7e9a057e55cb634bb21634ff6c19e7b98f7eba36af787b051884ce1d1648b5c9` | `513be691-3900-4d67-b4b7-61eb57ca3dec` | 识别小 gzip 根卷，Android 完成开机。 |
| `450661966b4ade2a68d1a3ee9ada34be88544dc2d7681c2980c34fe0e19f53c5` | `1877a348-e0e4-4eae-b494-770c102b962a` | 119,447,552 字节的镜像成功传输。Booter 识别完整 gzip 根卷的两端，Android 完成开机。 |

加入 `--xnu-entry <模式 14 内核> --launchd-probe` 时，Booter 通过 ADT 发布压缩卷和输出范围。XNU 将输入和输出映射在受管内存之外，用 zlib 验证完整 gzip 流并解压到 `0xa0000000`，供原有 BSD 路径以 `md0` 只读挂载。

`ff5be715ba44ba3f12b6c46b7a6257ba232a87fdc9eb1f6b711a44936d36f078` 在 2401 上解压了 1 MiB HFS+ 调试卷。日志记录了 `Z_STREAM_END`、实际读取长度、解压长度、只读挂载和 15 字节根卷标记校验。原版 dyld 再次报告缺少该小卷中没有的库，随后 Android 完成开机，boot ID 为 `cafe81f1-ff8f-46cb-8c2d-163989b198a3`。真机记录保存在 `work/a1260-windows-A12601A183202401/xnu-gzip-root-small-hardware.txt`。

完整 gzip 根卷的 XNU 临时启动镜像为 123,625,472 字节。第一次在解压阶段由硬件看门狗重启。加入解压范围的数据缓存和进度记录后，第二次记录到 64 MiB 已输出，随后仍由硬件看门狗重启。这两次重启后 Android 均完成开机。

解压循环现以 8 MiB 为步长。只有 zlib 返回正常状态并且输出增加时，才经 MT6580 看门狗的重载寄存器刷新 LK 原有看门狗。解压前后恢复 XNU 的缓存配置，挂载前校验完整输入和输出长度及 HFS+ 卷标识。

`e7033e23fc9c2ea3c7617ceaa7a80964f4f848c2c0975c3dc10031ed8b84e5a3` 在 2401 上完成了含完整 10B329 缓存的 320 MiB 根卷解压、gzip 完整性校验和 `md0` 只读挂载。pstore 记录 `RAMDisk gzip: result 1 input 6b98b39 output 14000000`。Android 回退 boot ID 为 `392db67e-ada9-45fc-9eba-8c5ed4a50d82`，`sys.boot_completed=1`，完整记录在 `work/a1260-windows-A12601A183202401/xnu-gzip-root-watchdog-full-hardware.txt`。

`33308d1f348bf09088f098da5ab48440da96483c7d41fde1aebfccd81bb7e2a4` 的 PID 1 调用追踪记录显示，dyld 成功打开原版缓存，读了头部 8 KiB，随后用四条记录调用 `shared_region_map_and_slide_np`（438）。该调用返回 `EINVAL`，随后 dyld 回退到按路径查找 `libbsm.0.dylib` 并收到 `ENOENT`。完整记录保存在 `work/a1260-windows-A12601A183202401/xnu-gzip-root-syscall-full-hardware.txt`。Booter 的模拟测试也覆盖了附加载荷传输截断时恢复 Android initrd 边界，记录见 `work/a1260-probe-build/a1260-transport-fallback.txt`。

## LZ4 大根卷

当 `build.py --xnu-rootfs <根卷.hfs> --launchd-probe --xnu-entry <模式 14 内核>` 收到大于 1 MiB 的原始根卷时，构建器以 LZ4 压缩该卷，经同一 initrd 尾部传输。Booter 做边界检查和 Adler-32 校验，在受管 RAM 之外解压，然后把原始 HFS+ 卷交给 XNU 映射和只读挂载。

2 MiB 测试卷已在 Cortex-A7 模拟环境中逐字节复核。XNU 完成只读挂载，执行测试 PID 1 并把控制权交回 Linux，记录见 `work/a1260-probe-build/a1260-lz4-root-regression.txt`。含完整 10B329 共享缓存的 288 MiB 卷打包后为 134,115,328 字节，距该机的下载上限还有 102,400 字节。主机复算解压内容与测试卷一致。

`7cc238602c51d7e95680f877adb2942a6a2db7c356fb3f837c4a9cf246dae721` 在 2401 上通过 Windows Fastboot 临时启动。Booter 验证了 288 MiB 根卷，XNU 只读挂载 `md0` 并读取根卷标记。采用 ARMv7 的 32 字节映射条目后，原版缓存的四条映射均通过内核检查，系统调用 438 返回成功。随后 PID 1 在用户态异常处理阶段触发检查点超时。Android 再次完成开机，boot ID 为 `3128e0e1-997e-4ade-8390-46dd3ccbd7de`。完整记录见 `work/a1260-windows-A12601A183202401/xnu-lz4-root-cacheabi-full-hardware.txt`。

进一步的真机记录显示，PID 1 在共享缓存里的 `libstdc++.6.dylib` 指令处写入同一映像的 `__DATA,__data` 区。ARM 短描述符状态为 `0x80f`，表示页写权限异常。在 10 秒检查点内，同一指令和地址连续触发 12,497 次异常，`vm_fault` 返回 `KERN_SUCCESS`。相关记录在 `work/a1260-windows-A12601A183202401/xnu-lz4-root-last-fault-full-hardware.txt` 和 `work/a1260-ios613/evidence/launchd-cache-write-fault.txt`。模式 14 现将普通用户页标记为非全局，并在 TLB 失效前完成页表写入。

`a3f2e266fcd86c8dceee3ae0da8e73523e1c66299cafa16ac0b61e2eb6474b88` 的真机复测越过了重复写异常。原版 PID 1 成功调用 `bsdthread_register`、`thread_selfid`、`mmap`、`mprotect` 和 `proc_info`。10 秒超时时共记录 817 次用户缺页，最后一条只出现一次并由 VM 正常处理。最后一次用户态 IRQ 的 PC 位于共享缓存中的 `libxpc.dylib`，按本轮实际加载偏移换算的地址见 `work/a1260-ios613/evidence/launchd-cache-tlb-after.txt`。当前证据覆盖原版缓存映射和库代码执行，`launchd` 主入口与持续运行仍待验证。Android 完成开机，boot ID 为 `93652e6c-26b5-405d-a9a9-5308d5c2d77d`。真机记录见 `work/a1260-windows-A12601A183202401/xnu-lz4-root-tlb-full-hardware.txt`。

### M5 实机闭环：原版 `launchd` + `launchctl` + `fsck` + `mount_hfs` + `syslogd` + `notifyd` 与实时屏幕调试控制台

模式 14 新增了 480×800×32bpp 实时屏幕调试控制台（`osfmk/arm/a1260_fb_font.h`、`osfmk/arm/arm_init.c`，复用 LK 的 `0xbfb77000` 帧缓冲）、子进程 syscall/exec/exit 追踪与 `allproc` 进程表转储，并在 `panic_epilogue()` 中接入了自动回落 Android，同时修复了 iOS 6 `posix_spawn` 的 `attr_size` 截断拷贝与 `PSPA_IMP_WATCHPORTS`（`port_type == 3`）兼容问题（`bsd/kern/kern_exec.c`）。

`2fe78aea02002a0607f3aad9fcd8161b6c0918e0d31a0948b82321c6067ed58c`（`a1260-2401-xnu-gzip-root-launchd-services-v3.img`）在 2401 真机上通过 Windows Fastboot 临时启动并回落 Android（boot ID `e8e68c3e-8a9e-4ac0-a134-42a51400aead`，记录见 `work/a1260-windows-A12601A183202401/xnu-gzip-root-launchd-services-v3-hardware.txt.full`）。原版 `10B329` 启动链路完整跑通：`launchd`（PID 1）→ `launchctl`（PID 2）→ `fsck`（PID 3，exit 0）→ `mount`（PID 4，exit 0）→ `mount_hfs`（PID 5，`mount() err=0`，重挂载 `/` 为可写）→ `posix_spawn` 成功拉起 `/usr/sbin/syslogd`（PID 6）与 `/usr/sbin/notifyd`（PID 7），超时转储时 5 个 Darwin 进程全部并发存活，零崩溃。

### MT6580 MSDC0 只读 eMMC 驱动、ext4 镜像映射 + 内存 COW 与完整 1.26 GiB 原版 10B329 启动

为彻底摆脱 RAMDisk 体积与解压耗时限制，新增了严格只读的 MT6580 MSDC0 驱动（`pexpert/arm/pe_mt6580_msdc.c`）、IOKit 存储栈与 GPT 分区解析器（`iokit/Drivers/KernelBuiltIn/ARM/AppleARMPlatform/AppleMT6580MSDC.cpp`），并复用 `leo_cow.c` 实现了位于 Android `/data/a1260-ios613.hfs`（未加密 ext4，`userdata` p21）的只读 ext4 extent 虚拟盘与易失性内存 Copy-on-Write 叠加层（物理 eMMC 全程无任何写操作码），以及 booter 的 `--emmc-root` 无 RAMDisk 启动模式（约 10.5 MiB 镜像、88 MiB XNU DRAM、0.4 秒 Fastboot 启动）。同期修复了 `sched_prim.c:choose_processor` 在 RT 线程 `deadline == 0` 且 `fd_processor == NULL` 时返回空指针的缺陷，清除了 `locore.s` 继承自 LK 的 `SCTLR.A` 对齐异常位，并在 `bsd/kern/decmpfs.c` 中内建了 Apple HFS+ 透明压缩（`decmpfs` Type 3 内联 zlib 与 Type 4 资源分支 64 KiB 分块 zlib）解压器。

真机验证证据（均在 `A12601A183202401` 通过临时 `fastboot boot` 完成，未刷写任何分区）：
- **整盘 eMMC + 22 个 GPT 分区 + `/dev/disk0s1..22`**：`a3a3d437f592c968d7b39b9a62868ccdb6bf8688e45fc7ac3d589075748ec712`（`a1260-2401-xnu-emmc-probe-v4.img`，boot ID `373a92d6-2774-4fd5-aaae-262f03ad704c`，记录见 `work/a1260-windows-A12601A183202401/xnu-emmc-probe-v4-hardware.txt.full`）。验证 `EXT_CSD` 15,269,888 扇区、`LBA0 fnv=a150120f`、`LBA1 fnv=cd8792a0` 与 Android 逐字节一致，经 IOKit 存储栈验证 `boot(p7)` 头 `ANDROID!`，devfs 完整创建 `/dev/disk0` 与 `/dev/disk0s1..22`。
- **288 MiB 根卷 eMMC 实机启动（M5 全链路）**：`430815221cdb33899bd3bde777c91d2bbc7f6e562145df07969afce9307c2049`（`a1260-2401-xnu-emmc-root-v5.img`，boot ID `35f4fdb2-f6f1-4999-9910-44702e36d13a`，记录见 `work/a1260-windows-A12601A183202401/xnu-emmc-root-288m-v5-hardware.txt.full`）。`CMD23+CMD18` 512 KiB 基准实测 `4312 KB/s`（118 ms，零错误），从 `/dev/disk1`（8 MiB 内存 COW）完整拉起 `launchd`、`launchctl`、`fsck`、`mount`、`mount_hfs`、`syslogd`、`notifyd`。
- **1.26 GiB 完整原版 `BrightonMaps10B329.N78OS`（HFSX + Journaled + `decmpfs` Type 3/4）eMMC 实机启动**：`374c0931d599253cb3e7e7565454a6a7f4156b077f9af62447eac0e9d0bb373f`（`a1260-2401-xnu-emmc-root-full-v3.img`，boot ID `8f826345-08b1-40e5-a30e-317951d3d5d6`，记录见 `work/a1260-windows-A12601A183202401/xnu-emmc-root-full-10b329-v3-hardware.txt.full`）。实测吞吐 `4305 KB/s`，16 MiB 内存 COW，透明解压并完整跑通 `launchd` → `launchctl` → `fsck`（exit 0）→ `mount`（exit 0）→ `mount_hfs`（`mount() err=0`，exit 0）→ `/usr/libexec/FinishRestoreFromBackup`（exit 0）→ `/usr/libexec/cc_fips_test`（创建 `/var/db/FIPS`）。
