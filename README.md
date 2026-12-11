# A1260-iOS (iOS 6.1.3 on MediaTek MT6580)

Native port of **iOS 6.1.3 (`10B329`, iPod5,1 / `N78AP`)** running on an ARMv7 XNU kernel onto the MediaTek **MT6580** smartphone **A1260** (`WT6580_WE_N`, Cortex-A7, 480×800 LCD, 1 GiB DRAM, 7.28 GiB eMMC).

## Hardware-Verified Milestones (v97)

- **Boot & Memory**: Custom ARMv7 LK handoff shim + XNU 384 MiB physical window (`0xa0000000`, `a1260_emmc_root=1`), 13 MHz GPT6 / architectural timer, GICv2 IRQs, full VFPv4/NEON lazy context switching (`init_vfp` + `FPEXC=0` at boot).
- **Persistent Storage**: MT6580 MSDC0 PIO read + extent-whitelisted persistent `CMD24` write (`MSDC_IOCON=0x10a`, `MSDC_PATCH_BIT=0x403c000f`) strictly fenced inside `/data/a1260-ios613.hfs` mapped ext4 extents while keeping raw `/dev/disk0` read-only.
- **Display (M6)**: Contiguous `IOSurface` pool (`0xb8200000`) + `IOMobileFramebuffer` user client rendering live 480×800 BGRA frames to the physical LCD (`fb_frames=1300+`).
- **Touch & Buttons (M7)**: MT6580 I2C1 + MT6350 VGP1 2.8V `FT6336U` touch driver (`chip=0x64`, `vendor=0x11`) emitting the exact iOS 6.1.3 224-byte `IOHIDEvent` digitizer wire format through `IOSharedDataQueue` -> `backboardd` -> `SpringBoard`.
  - **Short-press Power key**: Native iOS Home/Wake button (`Consumer 0x0c / 0x40`, 56-byte `IOHIDEvent` keyboard packet).
  - **Long-hold Power key (~5s)**: Clean warm reboot back to Android preserving `/sys/fs/pstore/console-ramoops-0`.
- **iOS 6.1.3 Userland Compatibility**:
  - Built-in `AppleMobileFileIntegrity` (AMFI) and `AppleKeyStore` (AKS, unlocked / no passcode) IOKit stubs.
  - Native `lockdownd` dev-board activation (`N78DEV` for `lockdownd` only -> `ActivationState = Activated`).
  - `mediaserverd` `VirtualAudio.plugin` -> `ENOENT` fallback to `NullHALPlugin.pdev` (eliminates CoreMedia/CoreAudio deadlock and 15s `_FigRPCTimeout_KillAndForceCrashReport`).
  - Embedded syscalls `435` (`pid_hibernate`), `436` (`pid_shutdown_sockets`), `440..442`, `Sandbox` call `0/1`, and `copypv` fix.
  - Verified full 10-minute interactive **iOS 6.1.3 SpringBoard Home Screen** & stock app session on `A12601A183202213` (`boot_id=9bbd95a2-6838-4923-9835-793b24999540`, `fb_frames=1300`, `732` touches + `34` Home presses, `14,009` eMMC sectors written, `0` crashes, `0` panics).

## Repository Layout

- `boot/probe/` — ARMv7 boot shim (`start.S`, `probe.c`, `handoff.c`), `build.py`, `make_rootfs.py`, Unicorn regression suite (`test_probe.py`), and device boot/log helpers (`boot-linux-usbip.sh`, `boot-windows-usb.sh`).
- `kernel/` — XNU build script (`build-arm32-xnu.sh`), Linux host build patch (`hd2-linux-build.patch`), and the complete MT6580/A1260 XNU kernel patch (`mt6580-entry.patch`, exported from XNU branch `a1260-mt6580` on top of `xnu/hd2-source` `8137aa2`).
- `docs/` — Architecture, hardware inventory, userland compatibility notes, and open risks.

## Build & Boot Quick Reference

```bash
# Build ARMv7 XNU kernel (from parent workspace containing work/a1260-xnu/hd2)
A1260_XNU_ENTRY_CHECK=14 bash outputs/A1260-iOS/kernel/build-arm32-xnu.sh

# Pack & boot on Linux/WSL usbip device (dedicated adb port 5038)
bash outputs/A1260-iOS/boot/probe/boot-linux-usbip.sh <tag>

# Pack & boot on Windows USB device (Windows adb port 5037)
bash outputs/A1260-iOS/boot/probe/boot-windows-usb.sh <tag>
```
