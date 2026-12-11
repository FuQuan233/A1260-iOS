# ARM32 XNU 基线比较

## 技术决策

**Likely**。将 `Garysss123/xnu-hd2@8137aa25cd2188a270711e74b2a63346f381f67d` 固定为 A1260 的 M1 工程基线。先编译原有 `QSD8250_LEO` 配置，`ARMPBA8` 可用于模拟器对照。A1260 后续建立独立 MT6580 配置。Nano 提供要核对的 iOS ABI 改动，Apple 公布的 2050.22.13 提供同期公开接口参考。两边项目的 `xnu/config/MasterVersion` 首行均为 `13.0.0`，且 Nano README 称基础源自 iOS 4 时代。这个版本值不足以确认 iPod5,1 原厂内核的 XNU build。[xnu/config/MasterVersion](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/config/MasterVersion#L1-L8) · [xnu/config/MasterVersion](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/config/MasterVersion#L1-L8) · [README.md](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/README.md#L91-L103) · [xnu/makedefs/MakeInc.def](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/makedefs/MakeInc.def#L318-L326)

**Verified**。Nano 把 XNU 作为普通 Git 树内嵌。两棵树 merge-base 正是上述 HD2 提交，并且该提交是 Nano HEAD 的祖先。以 Git blob 内容做比较，在 `xnu/` 下 HD2 含 3835 个路径，Nano 含 3853 个路径。新增 18，删除 0，既有内容变更 123。只改执行位的条目未计入。

| 子树 | 新增 | 既有内容变更 |
| --- | --- | --- |
| `bsd` | 3 | 49 |
| `config` | 0 | 1 |
| `iokit` | 10 | 10 |
| `libkern` | 0 | 7 |
| `makedefs` | 0 | 1 |
| `osfmk` | 3 | 50 |
| `pexpert` | 2 | 3 |
| `security` | 0 | 2 |

[固定两端的 Git 比较](https://github.com/nfzerox/iOSOniPodNano/compare/8137aa25cd2188a270711e74b2a63346f381f67d...a89d68642d1ac50bca94be6c42b58fa25440550d)。复核入口为 `git merge-base <HD2> <Nano>`，随后以 `git ls-tree -rz <commit>:xnu` 比对路径和 blob ID。

## 差异的用途

| 类别 | 审计结论 |
| --- | --- |
| ARM32 共通启动、MMU、异常 | **Verified**。两棵树都有 `locore.s`、`arm_vm_init.c`、ARMv7 cache/CP15 代码。Nano 修改了 `locore.s`、`arm_vm_init.c`、`pmap.c`、cache/VFP 与异常框架。部分分支显式带 N31 或 Leo 宏。可抽离的代码须按 hunk 验证 CPU 和配置条件。[xnu/osfmk/arm/locore.s](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/osfmk/arm/locore.s#L39-L108) · [xnu/osfmk/arm/pmap.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/arm/pmap.c#L204-L218) |
| iOS 1–6 兼容候选 | **Verified**。Nano 源码含 iOS 版本判断、IOSurface 相关实现、旧共享区布局及按版本选择 VM ABI 的逻辑。iOS 6 已有参考的 commpage、Mach trap、shared cache 和 launchd 行为。是否覆盖 10B329 是 **Unknown**。[xnu/osfmk/arm/ios7_compat.h](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/arm/ios7_compat.h#L1-L70) · [xnu/osfmk/ipc/mach_kernelrpc.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/ipc/mach_kernelrpc.c#L231-L256) · [xnu/osfmk/vm/vm_shared_region.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/vm/vm_shared_region.c#L625-L658) |
| iOS 7–10 兼容 | **Verified**。有后代共享区布局与 cache slide info 处理，及新版 UI/IOKit 路径。iOS 6 只纳入其二进制或运行日志证实需要的行为。[xnu/osfmk/vm/vm_shared_region.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/vm/vm_shared_region.c#L625-L658) · [xnu/osfmk/vm/vm_shared_region.c](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/vm/vm_shared_region.c#L1560-L1641) |
| N31 与 Leo 板级代码 | **Rejected** 作为 MT6580 驱动。N31 注册自己的 Platform Expert，有 NAND、PowerVR 和多点输入传输。Leo 的 QSD8250 定时器、IRQ 与早期映射绑定另一套 SoC。可参考 IOKit 与硬件后端边界。[xnu/pexpert/conf/files.arm](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/pexpert/conf/files.arm) · [README.md](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/README.md#L95-L104) · [xnu/pexpert/arm/leo_qsd8250_timer.c](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/pexpert/arm/leo_qsd8250_timer.c#L1-L30) |
| 构建 | **Verified**。Nano 修改 `makedefs/MakeInc.def`和配置源文件列表，为 `SETUP` 下的三个脚本补了执行位，并增加 N31 外层 Makefile。其 macOS 命令与历史 ARM ld64 是可排查的线索。HD2 的 Linux 路径须先解决工具、SDK 及生成头闭包。[n31/Makefile](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/Makefile#L14-L45) · [n31/tools/build_ld64.sh](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/build_ld64.sh#L1-L14) · [xnu/README](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/README#L294-L316) |
| Cortex-A7 | **Likely**。ARMv7 通用入口适合作为起点。Cortex-A7 MIDR 识别、CP15 Cache/TLB、短描述符页表、异常及 NEON/VFP 必须保留单独验证。HD2 的 ARMv7 配置存在，MT6580 的中断控制器、时钟和 UART 仍需独立平台实现。[arch/arm/boot/dts/mediatek/mt6580.dtsi](https://github.com/FuQuan233/android_kernel_aic_a1260/blob/4a55151a0c259c15c991f9f3268f50b5537f6e84/arch/arm/boot/dts/mediatek/mt6580.dtsi#L20-L52) · [xnu/osfmk/arm/locore.s](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/osfmk/arm/locore.s#L39-L108) |

## M1 构建预检

**Verified**。Ubuntu Clang 14.0.0-1ubuntu1.1 成功把只引用 HD2 ARM 头文件的断言翻译单元编成 `MH_OBJECT`。LLVM 14 读出 cputype `0x0c`、subtype `0x09 (ARM_V7)`、32-bit，产物 SHA-256 为 `c27baf70dfc05939726d379e86f28d0a90f12c38d1bb3e79d123aab9a6c0506a`。以下命令在检出 HD2 的根目录复现相同类型和布局检查。

```sh
clang -I "$PWD/xnu" -target armv7-apple-ios6.0 -ffreestanding \
  -std=c11 -Wall -Wextra -Werror -x c -c -o /tmp/a1260-boot-args.armv7.o - <<'EOF'
#include <stddef.h>
#include <stdint.h>
#include "pexpert/pexpert/arm/boot.h"
_Static_assert(sizeof(void *) == 4, "ARM32 pointers");
_Static_assert(sizeof(Boot_Video) == 24, "Boot_Video");
_Static_assert(sizeof(boot_args) == 312, "boot_args");
_Static_assert(offsetof(boot_args, topOfKernelData) == 16, "topOfKernelData");
_Static_assert(offsetof(boot_args, Video) == 20, "Video");
_Static_assert(offsetof(boot_args, deviceTreeP) == 48, "deviceTreeP");
_Static_assert(offsetof(boot_args, CommandLine) == 56, "CommandLine");
const unsigned boot_args_size = sizeof(boot_args);
EOF
llvm-readobj-14 --file-headers /tmp/a1260-boot-args.armv7.o
```

**历史预检**。当时尚未验证干净构建。主机未找到 `xcrun`、`mig`、`ld64`、`ld64.lld` 或 `qemu-system-arm`。原树 Linux dry-run 出现缺 `xcrun`、回落到 `ARMPBA8` 的递归导出路径及导出规则报错。M1 尚需固定可提供 ARMv7 的 Clang 和 Darwin 链接器、匹配的 SDK/内核头、MIG 及生成工具。Nano 固定的 `cctools-port@ef969083aecf77dee1814d6961a06b88af23edef` 可作链接器候选。SDK 选择待实测。完整构建通过后记录实际参数、链接结果、Mach-O 段、符号和 hash。[xnu/makedefs/MakeInc.cmd](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/xnu/makedefs/MakeInc.cmd#L204-L308) · [SOURCE-AUDIT.md](https://github.com/Garysss123/xnu-hd2/blob/8137aa25cd2188a270711e74b2a63346f381f67d/SOURCE-AUDIT.md#L19-L43) · [n31/tools/build_ld64.sh](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/n31/tools/build_ld64.sh#L1-L36)


## ARMv7 链接工具进展

**Verified（2026-12-09）**。现有 Android LLVM 20 的 `ld64.lld` 拒绝 `-arch armv7`。在独立工作目录从 `cctools-port@ef969083aecf77dee1814d6961a06b88af23edef` 构建了 ld64 957.1。宿主使用 Ubuntu 的 BlocksRuntime、libdispatch、libkqueue 和 libpthread-workqueue。旧 libdispatch 通过构建时注入的头文件适配 `DISPATCH_APPLY_AUTO`、`DISPATCH_QUEUE_SERIAL` 和 `dispatch_queue_global_t`。原 cctools 源码保持原样。用 `-Z -arch armv7 -static -e _entry -platform_version ios 6.0 6.1` 成功链接对齐的 ARM 汇编入口，LLVM 读出 32-bit `MH_EXECUTE`、CPU Arm 和 subtype `ARM_V7`。该测试产物 SHA-256 为 `8ff760e8b4c1b6cb85cdcf1faa9b790a2b54e3740cad0c1f6d74d13e09c4ca6c`。[cctools-port 固定源码](https://github.com/tpoechtrager/cctools-port/commit/ef969083aecf77dee1814d6961a06b88af23edef)

## XNU 整树构建

**Verified（2026-12-09）**。固定的 HD2 源码在 WSL/Linux 的空构建目录通过 `make all`，构建目标为 `DEVELOPMENT ARM ARMPBA8`。最终链接输入列表有 733 项。产物是 32 位 ARMv7 `MH_EXECUTE`。`LC_UNIXTHREAD` 的 PC 为 `0x800e38e0`，与 `__start` 符号一致。保留符号的版本经 `llvm-nm --undefined-only` 检查结果为空。构建时沿用源码树自带及导出的头文件，使用空 SDK 目录作为 Makefile 路径变量，Mach-O 的最低系统版本字段为 iOS 6.0。没有使用 Xcode 提供的 SDK。

| 产物 | SHA-256 |
| --- | --- |
| [内核](../kernel/mach.development.armpba8) | `b32ad29b618c0e73c7b56957e7245834ca5143e4a06219a076cf2104cef77c5b` |
| [带符号内核](../kernel/mach.development.armpba8.sys) | `0a6837ab311406c6342ddb518de41da98d3fc4086047516ff768d1c14d09167a` |

[构建入口](../kernel/build-arm32-xnu.sh) · [HD2 源码补丁](../kernel/hd2-linux-build.patch)

在此次工作目录可直接用 `bash outputs/A1260-iOS/kernel/build-arm32-xnu.sh` 重跑，默认使用已准备好的本地工具。重新检出时，先对 `8137aa25cd2188a270711e74b2a63346f381f67d` 应用补丁，然后以 `A1260_XNU_SOURCE` 指定其 `xnu/` 路径。脚本支持设置 `A1260_XNU_TOOLS`、`A1260_CLANG_BIN`、`A1260_LD64`、`A1260_LD64_LIBS`、`A1260_XNU_SDK` 和 `A1260_XNU_BUILD_DIR`。目标编译器为 Android Clang r547379，链接器为上述 ld64 957.1。宿主 MIG 取自跨平台 `bootstrap_cmds-138@f337e600741638896fb6056ce87c6479f74b89a3`，配合 `unifdef@08d12cd3059fe072929ea001ad9833f5487fd355`、tcsh 6.21 和基于 cctools 的 Mach-O 工具。[MIG 源码](https://github.com/markmentovai/bootstrap_cmds/commit/f337e600741638896fb6056ce87c6479f74b89a3) · [unifdef 源码](https://github.com/fanf2/unifdef/commit/08d12cd3059fe072929ea001ad9833f5487fd355)

适配内容包括补齐 IOKit 存储头导出、处理 ARM 汇编的旧语法和空 `assym.s`、限制 Leo 专用头的适用配置，以及恢复同源 Nano 树中用于回收内核 Mach 消息的实现。Clang 20 禁用 Mach-O 的 atexit 析构降级，保留 XNU 使用的 `__mod_term_func`。对 `pf.o` 保留对齐告警，并解除该告警的构建阻断。用实际生成的 `assym.s` 核对了 `topOfKernelData=16`、`Video=20`、`deviceTreeP=48`，与此前真机交接使用的 ARM32 布局一致。[同源 IPC 实现](https://github.com/nfzerox/iOSOniPodNano/blob/a89d68642d1ac50bca94be6c42b58fa25440550d/xnu/osfmk/kern/ipc_mig.c#L236-L252) · [真机交接记录](../boot/probe/README.md#arm32-darwin-入口试验)

`QSD8250_LEO` 已通过目标编译并到达链接。公开树中 `leo_scanout_copy_row` 对应的实现未找到，部分 Leo 废弃或私有实现也尚未接入源文件列表。因此首个完整构建使用同树的 ARMPBA8 平台配置。该产物是 ARM32 构建基线，A1260 真机启动需要独立的 MT6580 平台适配及真正的 XNU 加载流程。
