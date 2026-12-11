#!/usr/bin/env python3
"""Prepend the ARM32 WT6580 probe to an existing local LineageOS boot image."""

import argparse
import ctypes
from pathlib import Path
import hashlib
import struct
import subprocess
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
PREFIX_SIZE = 0x4000
HANDOFF_PREFIX_SIZE = 0x10000
HANDOFF_TEXT_OFFSET = 0x4000
HANDOFF_BSS_OFFSET = 0x5000
HANDOFF_LINK_BASE = 0x81008000
BOOT_CAPACITY = 16 * 1024 * 1024
FASTBOOT_CAPACITY = 128 * 1024 * 1024
TRANSPORT_RAMDISK_ADDR = 0x90000000
TRANSPORT_ROOTFS_LIMIT = 320 * 1024 * 1024
ZIMAGE_MAGIC = 0x016F2818
PROBE_MAGIC = 0x41313236
FDT_MAGIC = 0xD00DFEED
BSD_ROOT_MARKER = 0x584E553D
PID1_MARKER = 0x584E553E
ROOTFS_LIMIT = 0x100000


def run(*args):
    return subprocess.check_output([str(arg) for arg in args], text=True).strip()


def read_parts(image, *, transport=False):
    capacity = FASTBOOT_CAPACITY if transport else BOOT_CAPACITY
    ramdisk_addr = TRANSPORT_RAMDISK_ADDR if transport else 0x84000000
    if len(image) < 2048 or len(image) > capacity or image[:8] != b"ANDROID!":
        raise ValueError("Expected an A1260 Android boot image within the selected size limit")
    if image[-64:-60] == b"AVBf":
        raise ValueError("The input has an AVB footer")
    fields = struct.unpack_from("<10I", image, 8)
    ksize, kaddr, rsize, raddr, second, _, tags, page, version, _ = fields
    if (kaddr, raddr, tags, page, version) != (0x80008000, ramdisk_addr, 0x8E000000, 2048, 0):
        raise ValueError("Boot addresses, page size or header version differ from A1260")
    roffset = page + (ksize + page - 1) // page * page
    end = roffset + (rsize + page - 1) // page * page
    if second or end > len(image) or any(image[end:]):
        raise ValueError("Truncated boot image or unexpected extra payload")
    kernel = image[page:page + ksize]
    ramdisk = image[roffset:roffset + rsize]
    if len(kernel) < 48 or ramdisk[:2] != b"\x1f\x8b":
        raise ValueError("Expected a Linux zImage and gzip ramdisk")
    magic, start, end = struct.unpack_from("<III", kernel, 0x24)
    if magic != ZIMAGE_MAGIC or start != 0 or not 48 <= end <= len(kernel) - 8:
        raise ValueError("zImage has an unsupported load address or header")
    fdt_magic, fdt_length = struct.unpack_from(">II", kernel, end)
    if fdt_magic != FDT_MAGIC or fdt_length != len(kernel) - end:
        raise ValueError("Expected exactly one board DTB appended to the zImage")
    return kernel, end, ramdisk


def validate_dtb(path):
    compatible = run("fdtget", "-t", "s", path, "/", "compatible").split()
    if compatible == ["mediatek,MT6580"]:
        node = "/reserved-memory/pstore-reserved-memory@83f10000"
        name = run("fdtget", "-t", "s", path, node, "compatible")
        reg = run("fdtget", "-t", "x", path, node, "reg").split()
        if name != "mediatek,pstore" or [int(value, 16) for value in reg] != [0, 0x83F10000, 0, 0xE0000]:
            raise ValueError("The vendor DTB does not reserve the expected A1260 pstore area")
        return
    if "wingtech,wt6580-we-n" not in compatible or "mediatek,mt6580" not in compatible:
        raise ValueError("The input DTB is not the WT6580_WE_N LineageOS board")
    node = "/reserved-memory/ramoops@83fbf000"
    reg = run("fdtget", "-t", "x", path, node, "reg").split()
    size = run("fdtget", "-t", "x", path, node, "console-size")
    if [int(value, 16) for value in reg] != [0, 0x83FBF000, 0, 0x10000] or int(size, 16) != 0x10000:
        raise ValueError("The input Linux does not declare the expected ramoops console")
    properties = run("fdtget", "-p", path, node).splitlines()
    for name in ("ecc-size", "record-size", "pmsg-size", "ftrace-size"):
        if name in properties and int(run("fdtget", "-t", "x", path, node, name), 16):
            raise ValueError(f"The ramoops console has an incompatible {name}")


def make_fixture(args, temp, common, cflags):
    """Build the fixture's code and wrap it in a minimal ARMv7 MH_EXECUTE."""
    objects = temp / "payload.o"
    elf = temp / "payload.elf"
    binary = temp / "payload.bin"
    run(args.llvm_bin / "clang", *common, *cflags, "-c", HERE / "handoff_payload.c", "-o", objects)
    run(args.llvm_bin / "ld.lld", "-T", HERE / "probe.ld",
        "--defsym=PROBE_CODE_LIMIT=0x1000", "--entry=darwin_probe", "--no-undefined",
        "--fatal-warnings", objects, "-o", elf)
    run(args.llvm_bin / "llvm-objcopy", "-O", "binary", elf, binary)
    code = binary.read_bytes()
    if not code or len(code) > HANDOFF_BSS_OFFSET - HANDOFF_TEXT_OFFSET:
        raise ValueError("The fixture code must fit in its __TEXT page")

    # mach_header, two segment_command records and one LC_UNIXTHREAD.
    segment = struct.Struct("<II16s8I")
    thread_size = 16 + 17 * 4
    cmdsize = 2 * segment.size + thread_size
    address = HANDOFF_LINK_BASE + HANDOFF_TEXT_OFFSET
    header = struct.pack("<7I", 0xFEEDFACE, 12, 9, 2, 3, cmdsize, 1)
    text = segment.pack(1, segment.size, b"__TEXT", address, 0x1000,
                        len(header) + cmdsize, len(code), 5, 5, 0, 0)
    bss = segment.pack(1, segment.size, b"__DATA", HANDOFF_LINK_BASE + HANDOFF_BSS_OFFSET,
                       0x1000, 0, 0, 3, 3, 0, 0)
    registers = [0] * 17
    registers[15] = address  # ARM thread state PC
    registers[16] = 0xD3    # ARM, SVC, IRQ/FIQ masked
    thread = struct.pack("<21I", 5, thread_size, 1, 17, *registers)
    fixture = temp / "fixture.macho"
    fixture.write_bytes(header + text + bss + thread + code)
    return fixture


def pack_xnu(path, has_rootfs, launchd_probe=False):
    image = path.read_bytes()
    if len(image) < 28 or len(image) > 0x1000000:
        raise ValueError("Invalid XNU Mach-O size")
    magic, cpu, subtype, kind, count, size, _ = struct.unpack_from("<7I", image)
    if (magic, cpu, subtype, kind) != (0xFEEDFACE, 12, 9, 2) or size > len(image) - 28:
        raise ValueError("Expected an ARMv7 XNU executable")
    segments = []
    entry = None
    cursor = 28
    for _ in range(count):
        if cursor + 8 > 28 + size:
            raise ValueError("Truncated XNU load command")
        cmd, length = struct.unpack_from("<2I", image, cursor)
        if not 8 <= length <= 28 + size - cursor or length % 4:
            raise ValueError("Invalid XNU load command size")
        if cmd == 1 and length >= 56:
            va, _, offset, length_on_disk = struct.unpack_from("<4I", image, cursor + 24)
            segments.append((va, offset, length_on_disk))
        if cmd == 5 and length == 84:
            entry = struct.unpack_from("<I", image, cursor + 76)[0]
        cursor += length
    for va, offset, length in segments:
        if entry is not None and 0 <= entry - va <= length - 12:
            location = offset + entry - va
            if location + 12 <= len(image):
                branch, marker1, marker2 = struct.unpack_from("<3I", image, location)
                if branch >> 24 == 0xEA and marker1 == 0x41313236 and 0x584E5531 <= marker2 <= PID1_MARKER:
                    break
    else:
        raise ValueError("XNU entry lacks the reversible A1260 checkpoint")

    if (marker2 >= BSD_ROOT_MARKER) != has_rootfs:
        raise ValueError("A root volume is required only for the BSD root and PID 1 checkpoints")
    if launchd_probe and marker2 != PID1_MARKER:
        raise ValueError("--launchd-probe requires the XNU PID 1 checkpoint")

    lz4 = ctypes.CDLL("liblz4.so.1")
    lz4.LZ4_compressBound.argtypes = (ctypes.c_int,)
    lz4.LZ4_compress_default.argtypes = (
        ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
    )
    capacity = lz4.LZ4_compressBound(len(image))
    compressed = ctypes.create_string_buffer(capacity)
    used = lz4.LZ4_compress_default(image, compressed, len(image), capacity)
    if not used:
        raise ValueError("Could not compress XNU")
    checksum = 2166136261
    for byte in image:
        checksum = ((checksum ^ byte) * 16777619) & 0xFFFFFFFF
    return struct.pack("<3I", 0x314C4E58, len(image), checksum) + compressed.raw[:used]


def pack_rootfs_lz4(rootfs):
    lz4 = ctypes.CDLL("liblz4.so.1")
    lz4.LZ4_compressBound.argtypes = (ctypes.c_int,)
    lz4.LZ4_compress_HC.argtypes = (ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int)
    output = ctypes.create_string_buffer(lz4.LZ4_compressBound(len(rootfs)))
    size = lz4.LZ4_compress_HC(rootfs, output, len(rootfs), len(output), 12)
    if not size:
        raise ValueError("Could not compress the HFS+ root volume")
    checksum = zlib.adler32(rootfs)
    return struct.pack("<4s2I", b"ARL4", len(rootfs), checksum) + output.raw[:size]


def make_prefix(args, temp, prefix_size, xnu, rootfs, transport):
    common = ["--target=armv7a-none-eabi", "-mcpu=cortex-a7", "-marm", "-mfloat-abi=soft"]
    cflags = ["-Os", "-mno-unaligned-access", "-ffreestanding", "-fpie", "-fno-stack-protector", "-fno-unwind-tables",
              "-fno-asynchronous-unwind-tables", "-Wall", "-Wextra", "-Werror"]
    definitions = [f"-DPROBE_PREFIX_SIZE={prefix_size}"]
    if transport:
        android_size, offset, size, checksum, expanded_size, lz4_root = transport
        definitions.extend(("-DPROBE_ROOT_TRANSPORT", f"-DPROBE_INITRD_ADDR={TRANSPORT_RAMDISK_ADDR}u",
                            f"-DPROBE_ANDROID_INITRD_SIZE={android_size}u",
                            f"-DPROBE_TRANSPORT_OFFSET={offset}u", f"-DPROBE_TRANSPORT_SIZE={size}u",
                            f"-DPROBE_TRANSPORT_CHECKSUM={checksum}u",
                            f"-DPROBE_TRANSPORT_EXPANDED_SIZE={expanded_size}u"))
        if lz4_root:
            definitions.append("-DPROBE_TRANSPORT_LZ4")
    objects = [temp / "start.o", temp / "probe.o"]
    code_limit = prefix_size - 4096
    if args.darwin_handoff or xnu:
        if xnu:
            fixture = temp / "xnu.lz4"
            fixture.write_bytes(xnu)
            definitions.append("-DPROBE_XNU_ENTRY")
            if args.launchd_probe or args.emmc_root:
                definitions.append("-DPROBE_LAUNCHD")
            if args.emmc_root:
                definitions.append("-DPROBE_EMMC_ROOT")
            if rootfs:
                root_path = temp / "root.hfs"
                root_path.write_bytes(rootfs)
                definitions.append(f'-DPROBE_ROOT_PAYLOAD="{root_path.resolve()}"')
        else:
            fixture = make_fixture(args, temp, common, cflags)
            code_limit = HANDOFF_TEXT_OFFSET
        definitions += ["-DPROBE_DARWIN_HANDOFF", f'-DPROBE_PAYLOAD="{fixture.resolve()}"']
        handoff = temp / "handoff.o"
        run(args.llvm_bin / "clang", *common, *cflags, *definitions,
            "-c", HERE / "handoff.c", "-o", handoff)
        objects.append(handoff)
    run(args.llvm_bin / "clang", *common, *definitions, "-c", HERE / "start.S", "-o", objects[0])
    run(args.llvm_bin / "clang", *common, *cflags, *definitions,
        f"-DPROBE_HOLD={args.hold_loops}u", f"-DPROBE_DRAW_SCREEN={int(not args.log_only)}",
        "-c", HERE / "probe.c", "-o", objects[1])
    run(args.llvm_bin / "ld.lld", "-T", HERE / "probe.ld", f"--defsym=PROBE_CODE_LIMIT={code_limit}",
        "--no-undefined", "--fatal-warnings", *objects, "-o", temp / "probe.elf")
    run(args.llvm_bin / "llvm-objcopy", "-O", "binary", temp / "probe.elf", temp / "probe.bin")
    binary = (temp / "probe.bin").read_bytes()
    if not 48 <= len(binary) <= code_limit:
        raise ValueError("Probe would overlap its workspace or stack")
    prefix = bytearray(binary.ljust(prefix_size, b"\0"))
    if struct.unpack_from("<III", prefix, 0x24) != (ZIMAGE_MAGIC, 0, 0):
        raise ValueError("Probe header or entry offset changed")
    return prefix


def build(args):
    stock = args.base.read_bytes()
    kernel, old_end, ramdisk = read_parts(stock)
    if len(kernel) >= 56 and struct.unpack_from("<I", kernel, 0x34)[0] == PROBE_MAGIC:
        raise ValueError("Use the original Android image, this input already has the probe")
    rootfs = args.xnu_rootfs.read_bytes() if args.xnu_rootfs else b""
    if args.xnu_rootfs and (not args.xnu_entry or not 4096 <= len(rootfs) <= TRANSPORT_ROOTFS_LIMIT or
                            len(rootfs) % 4096 or rootfs[1024:1028] not in (b"H+\x00\x04", b"HX\x00\x05")):
        raise ValueError("Expected a page-aligned raw HFS+ or HFSX root volume of at most 320 MiB")
    lz4_root = len(rootfs) > ROOTFS_LIMIT
    if lz4_root and not args.launchd_probe:
        raise ValueError("Large raw roots require --launchd-probe")
    xnu = pack_xnu(args.xnu_entry, bool(rootfs or args.rootfs_transport or args.emmc_root),
                   bool(args.launchd_probe or args.emmc_root)) if args.xnu_entry else None
    transport = None
    capacity = BOOT_CAPACITY
    if args.rootfs_transport or lz4_root:
        if lz4_root:
            payload = pack_rootfs_lz4(rootfs)
            expanded_size, checksum = struct.unpack_from("<2I", payload, 4)
            rootfs = b""
        else:
            payload = args.rootfs_transport.read_bytes()
            if len(payload) < 18 or payload[:3] != b"\x1f\x8b\x08":
                raise ValueError("Expected a gzip-compressed HFS+ transport payload")
            checksum, expanded_size = struct.unpack_from("<II", payload, len(payload) - 8)
        if not 4096 <= expanded_size <= TRANSPORT_ROOTFS_LIMIT or expanded_size % 4096:
            raise ValueError("Expected a page-aligned root volume of at most 320 MiB")
        offset = (len(ramdisk) + 4095) & ~4095
        transport = len(ramdisk), offset, len(payload), checksum, expanded_size, lz4_root
        ramdisk = ramdisk.ljust(offset, b"\0") + payload
        capacity = FASTBOOT_CAPACITY
    if xnu:
        # MiB multiples fit the ARM immediate used by the stack and Linux handoff.
        prefix_size = (len(xnu) + len(rootfs) + 0x10000 + 0xFFFFF) & ~0xFFFFF
    else:
        prefix_size = HANDOFF_PREFIX_SIZE if args.darwin_handoff else PREFIX_SIZE
    if prefix_size + len(stock) > capacity:
        raise ValueError("The prefixed image would exceed the selected size limit")
    with tempfile.TemporaryDirectory(prefix="a1260-probe-", dir=args.output.parent) as dirname:
        temp = Path(dirname)
        (temp / "board.dtb").write_bytes(kernel[old_end:])
        validate_dtb(temp / "board.dtb")
        prefix = make_prefix(args, temp, prefix_size, xnu, rootfs, transport)
        struct.pack_into("<I", prefix, 0x2C, prefix_size + old_end)
        (temp / "kernel").write_bytes(prefix + kernel)
        (temp / "ramdisk").write_bytes(ramdisk)

        # The board's existing packer uses the template length as the size cap.
        template = bytearray(stock[:2048])
        if transport:
            struct.pack_into("<I", template, 20, TRANSPORT_RAMDISK_ADDR)
        (temp / "template").write_bytes(template.ljust(capacity, b"\0"))
        output = temp / "boot.img"
        run("python3", args.aic_root / "kernel7/tools/wt6580/pack_boot.py",
            "--stock", temp / "template", "--ramdisk", temp / "ramdisk",
            "--kernel", temp / "kernel", "--output", output)

        image = output.read_bytes()
        new_kernel, new_end, new_ramdisk = read_parts(image, transport=bool(transport))
        if (new_end != prefix_size + old_end or new_kernel[prefix_size:] != kernel or
                new_ramdisk != ramdisk or image[12:16] != template[12:16] or
                image[20:576] != template[20:576] or
                (not transport and image[16:20] != template[16:20])):
            raise ValueError("Linux payload, ramdisk or existing header fields changed")
        output.replace(args.output)
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    home = Path.home()
    parser.add_argument("--aic-root", type=Path, default=home / "AIC")
    parser.add_argument("--base", type=Path, help="A1260 Android boot or recovery image, default from AIC build output")
    parser.add_argument("--llvm-bin", type=Path, default=home / "buildtools/linux-x86/clang-r547379/bin")
    parser.add_argument("--hold-loops", type=int, default=390_000_000)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--darwin-handoff", action="store_true", help="Load and call the built-in Mach-O fixture")
    mode.add_argument("--xnu-entry", type=Path, help="Load XNU built with a reversible A1260 checkpoint")
    parser.add_argument("--rootfs-transport", type=Path,
                        help="Attach a gzip root volume in RAM for the transport check or the XNU launchd probe")
    parser.add_argument("--xnu-rootfs", type=Path, help="Raw HFS+ root volume for the BSD root checkpoint")
    parser.add_argument("--launchd-probe", action="store_true",
                        help="Use /sbin/launchd as PID 1 and stream XNU diagnostics to the Android console reservation")
    parser.add_argument("--emmc-root", action="store_true",
                        help="Boot XNU directly from /data/a1260-ios613.hfs on MT6580 eMMC with volatile RAM COW (no RAMDisk)")
    parser.add_argument("--log-only", action="store_true", help="Skip all display register reads and drawing")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not args.base:
        args.base = args.aic_root / "lineage24/out/target/product/a1260/boot.img"
    if args.base.resolve() == args.output.resolve():
        parser.error("Use a different output file to preserve the original Android boot image")
    if args.emmc_root and (not args.xnu_entry or args.xnu_rootfs or args.rootfs_transport):
        parser.error("--emmc-root requires --xnu-entry and must not be combined with RAMDisk root options")
    if args.launchd_probe and not args.emmc_root and (not args.xnu_entry or not (args.xnu_rootfs or args.rootfs_transport)):
        parser.error("--launchd-probe requires --xnu-entry and a root volume")
    if args.rootfs_transport and (args.xnu_rootfs or args.darwin_handoff or
                                  (args.xnu_entry and not args.launchd_probe)):
        parser.error("--rootfs-transport is for the transport check or the XNU launchd probe")
    if not 0 <= args.hold_loops <= 500_000_000:
        parser.error("--hold-loops must be between zero and 500000000")
    try:
        image = build(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))
    print(f"{hashlib.sha256(image).hexdigest()}  {args.output}")


if __name__ == "__main__":
    main()
