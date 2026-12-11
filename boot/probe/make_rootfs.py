#!/usr/bin/env python3
"""Create the HFS+ fixture used by the A1260 BSD checkpoints."""

import argparse
from collections import Counter
from pathlib import Path, PurePosixPath
import struct
import subprocess
import tempfile

SIZE = 1024 * 1024
CACHE_ROOT_SIZE = 288 * SIZE
VOLUME_HEADER = 1024
NODE_DESCRIPTOR = 14
MARKER_NAME = "a1260-probe"
MARKER_DATA = b"A1260-HFS-ROOT\n"
DYLINKER_NAME = "a1260-dyld"
SHARED_CACHE_NAME = "System/Library/Caches/com.apple.dyld/dyld_shared_cache_armv7"
LAUNCHD_SERVICE_FILES = {
    "bin/launchctl": 0o100755,
    "sbin/fsck": 0o100755,
    "sbin/mount": 0o100755,
    "sbin/mount_hfs": 0o100755,
    "usr/sbin/notifyd": 0o100755,
    "usr/sbin/syslogd": 0o100755,
    "System/Library/LaunchDaemons/com.apple.notifyd.plist": 0o100644,
    "System/Library/LaunchDaemons/com.apple.syslogd.plist": 0o100644,
    "System/Library/CoreServices/SystemVersion.plist": 0o100644,
}
RAMDISK_FSTAB = b"/dev/md0 / hfs rw 0 0\n"
LAUNCHD_EMPTY_DIRS = (
    "dev",
    "tmp",
    "var/run",
    "var/tmp",
    "var/log",
    "var/db",
    "private/var/db/launchd.db",
    "private/var/log",
    "private/var/run",
    "private/var/tmp",
)


def add_dylinker_command(binary):
    """Replace the probe's optional LC_UUID with a same-sized LC_LOAD_DYLINKER."""
    image = bytearray(binary)
    count, commands_size, flags = struct.unpack_from("<3I", image, 16)
    end = 28 + commands_size
    if end > len(image) or count > commands_size // 8:
        raise ValueError("Invalid load commands in the PID 1 probe")
    cursor = 28
    uuid = None
    for _ in range(count):
        if end - cursor < 8:
            raise ValueError("Truncated load command in the PID 1 probe")
        command, size = struct.unpack_from("<2I", image, cursor)
        if size < 8 or size % 4 or size > end - cursor or command == 0xE:
            raise ValueError("Expected a static PID 1 probe with valid load commands")
        if command == 0x1B and size == 24:
            uuid = cursor
        cursor += size
    if uuid is None or cursor != end:
        raise ValueError("Expected the probe to contain a 24-byte LC_UUID")

    path = f"/{DYLINKER_NAME}".encode("ascii")
    struct.pack_into("<3I12s", image, uuid, 0xE, 24, 12, path)
    struct.pack_into("<I", image, 24, flags | 4)  # MH_DYLDLINK
    return image


def catalog_key(parent_id, name):
    encoded = name.encode("utf-16be")
    return struct.pack(">HIH", 6 + len(encoded), parent_id, len(name)) + encoded


def add_files(image, files, empty_directories=()):
    header = bytearray(image[VOLUME_HEADER:VOLUME_HEADER + 512])
    block_size, total, free, first_free = struct.unpack_from(">4I", header, 40)
    bitmap_block, = struct.unpack_from(">I", header, 112 + 16)
    catalog_block, = struct.unpack_from(">I", header, 272 + 16)
    catalog = catalog_block * block_size
    depth, root, records, first_leaf, last_leaf, node_size = struct.unpack_from(
        ">H4IH", image, catalog + NODE_DESCRIPTOR
    )
    if header[:4] != b"H+\x00\x04" or total * block_size != len(image) or (
        depth, root, records, first_leaf, last_leaf
    ) != (1, 1, 2, 1, 1):
        raise ValueError("Expected an empty HFS+ volume with a single catalog leaf")

    leaf = catalog + node_size
    offsets = [struct.unpack_from(">H", image, leaf + node_size - 2 * (i + 1))[0] for i in range(3)]
    folder = leaf + offsets[0]
    key_size, = struct.unpack_from(">H", image, folder)
    folder += 2 + key_size
    folder_type, _, valence = struct.unpack_from(">HHI", image, folder)
    if folder_type != 1 or valence:
        raise ValueError("Expected an empty root folder")

    bitmap = bitmap_block * block_size
    available = next((block for block in range(first_free, total - 1)
                      if not image[bitmap + block // 8] & (0x80 >> (block % 8))), None)
    if available is None:
        raise ValueError("No free allocation block for the test files")
    file_id, = struct.unpack_from(">I", header, 64)
    stamp, = struct.unpack_from(">I", header, 16)
    paths = [(PurePosixPath(name), data, mode) for name, data, mode in sorted(files)]
    root = PurePosixPath(".")
    requested_dirs = {PurePosixPath(name) for name in empty_directories}
    parents = {parent for path, _, _ in paths for parent in path.parents if parent != root}
    parents |= {parent for path in requested_dirs for parent in path.parents if parent != root}
    directories = sorted(parents | requested_dirs, key=lambda path: (len(path.parts), path))
    identifiers = {root: 2}
    children = Counter(path.parent for path, _, _ in paths)
    children.update(path.parent for path in directories)
    records = []

    def add_record(path, record, thread_type):
        name = path.name
        parent = identifiers[path.parent]
        records.append((parent, name.casefold(), catalog_key(parent, name) + record))
        thread = struct.pack(">HHIH", thread_type, 0, parent, len(name)) + name.encode("utf-16be")
        records.append((file_id, "", catalog_key(file_id, "") + thread))

    for path in directories:
        identifiers[path] = file_id
        record = bytearray(88)
        struct.pack_into(">HH7I", record, 0, 1, 0, children[path], file_id, stamp, stamp, 0, 0, 0)
        struct.pack_into(">H", record, 42, 0o40755)
        add_record(path, record, 3)
        file_id += 1

    for path, data, mode in paths:
        blocks = (len(data) + block_size - 1) // block_size
        end_block = available + blocks
        if not 0 < blocks <= free or end_block > total - 1 or any(
            image[bitmap + block // 8] & (0x80 >> (block % 8))
            for block in range(available, end_block)
        ):
            raise ValueError(f"No contiguous extent for {path}")
        for block in range(available, end_block):
            image[bitmap + block // 8] |= 0x80 >> (block % 8)
        data_offset = available * block_size
        image[data_offset:data_offset + len(data)] = data

        record = bytearray(248)
        struct.pack_into(">HH7I", record, 0, 2, 2, 0, file_id, stamp, stamp, 0, 0, 0)
        struct.pack_into(">H", record, 42, mode)
        struct.pack_into(">QIIII", record, 88, len(data), block_size, blocks, available, blocks)
        add_record(path, record, 4)
        available = end_block
        free -= blocks
        file_id += 1

    new_records = [record for _, _, record in sorted(records)]
    end = offsets[-1] + sum(map(len, new_records))
    if end > node_size - 2 * (len(offsets) + len(new_records)):
        raise ValueError("The files do not fit in the catalog leaf")
    for record in new_records:
        offset = offsets[-1]
        offsets.append(offset + len(record))
        image[leaf + offset:leaf + offsets[-1]] = record
    for i, offset in enumerate(offsets):
        struct.pack_into(">H", image, leaf + node_size - 2 * (i + 1), offset)
    struct.pack_into(">H", image, leaf + 10, len(offsets) - 1)
    struct.pack_into(">I", image, catalog + NODE_DESCRIPTOR + 6, len(offsets) - 1)
    struct.pack_into(">I", image, folder + 4, children[root])
    struct.pack_into(">II", header, 32, len(files), len(directories))
    struct.pack_into(">II", header, 48, free, available)
    struct.pack_into(">I", header, 64, file_id)
    image[VOLUME_HEADER:VOLUME_HEADER + 512] = header
    image[-VOLUME_HEADER:-VOLUME_HEADER + 512] = header


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mkfs", default="mkfs.hfsplus")
    parser.add_argument("--fsck", default="fsck.hfsplus")
    parser.add_argument("--pid1", type=Path, help="include the ARMv7 probe as /a1260-init")
    parser.add_argument("--dylinker", type=Path, help="register the ARMv7 interpreter as /a1260-dyld")
    parser.add_argument("--stock-root", type=Path, help="include the original /sbin/launchd and /usr/lib/dyld from a local directory")
    parser.add_argument("--with-shared-cache", action="store_true",
                        help="include the original ARMv7 shared cache in a larger HFS+ volume")
    parser.add_argument("--with-launchd-services", action="store_true",
                        help="include the original launchctl, notifyd, and notifyd job from the stock root")
    parser.add_argument("--root-dev", default="/dev/md0",
                        help="root block device path written into /etc/fstab (default: /dev/md0)")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    if args.dylinker and not args.pid1:
        parser.error("--dylinker requires --pid1")
    if args.stock_root and args.pid1:
        parser.error("--stock-root and --pid1 are mutually exclusive")
    if args.with_shared_cache and not args.stock_root:
        parser.error("--with-shared-cache requires --stock-root")
    if args.with_launchd_services and not args.with_shared_cache:
        parser.error("--with-launchd-services requires --with-shared-cache")
    with tempfile.TemporaryDirectory(dir=args.output.parent) as directory:
        path = Path(directory) / "a1260-root.hfs"
        with path.open("wb") as output:
            output.truncate(CACHE_ROOT_SIZE if args.with_shared_cache else SIZE)
        mkfs_args = [args.mkfs, "-v", "A1260Probe"]
        if args.with_launchd_services:
            mkfs_args.extend(["-n", "c=16384"])
        subprocess.run([*mkfs_args, path], check=True)
        image = bytearray(path.read_bytes())
        files = [(MARKER_NAME, MARKER_DATA, 0o100644)]
        if args.stock_root:
            for name, kind in (("sbin/launchd", 2), ("usr/lib/dyld", 7)):
                binary = (args.stock_root / name).read_bytes()
                if len(binary) < 28 or struct.unpack_from("<4I", binary) != (0xFEEDFACE, 12, 9, kind):
                    parser.error(f"{name} must be a thin ARMv7 Mach-O")
                files.append((name, binary, 0o100755))
            if args.with_shared_cache:
                cache = (args.stock_root / SHARED_CACHE_NAME).read_bytes()
                if cache[:16] != b"dyld_v1   armv7\0":
                    parser.error(f"{SHARED_CACHE_NAME} must be a version 1 ARMv7 dyld cache")
                files.append((SHARED_CACHE_NAME, cache, 0o100644))
            if args.with_launchd_services:
                for name, mode in LAUNCHD_SERVICE_FILES.items():
                    binary = (args.stock_root / name).read_bytes()
                    if mode & 0o111 and (len(binary) < 28 or
                                         struct.unpack_from("<4I", binary) != (0xFEEDFACE, 12, 9, 2)):
                        parser.error(f"{name} must be a thin ARMv7 Mach-O executable")
                    files.append((name, binary, mode))
                fstab = f"{args.root_dev} / hfs rw 0 0\n".encode("ascii")
                files.append(("etc/fstab", fstab, 0o100644))
        if args.pid1:
            binary = args.pid1.read_bytes()
            if len(binary) < 28 or struct.unpack_from("<4I", binary) != (0xFEEDFACE, 12, 9, 2):
                parser.error("--pid1 must be an ARMv7 Mach-O executable")
            if args.dylinker:
                dylinker = args.dylinker.read_bytes()
                if len(dylinker) < 28 or struct.unpack_from("<4I", dylinker) != (0xFEEDFACE, 12, 9, 7):
                    parser.error("--dylinker must be an ARMv7 Mach-O interpreter")
                try:
                    binary = add_dylinker_command(binary)
                except ValueError as error:
                    parser.error(str(error))
                files.append((DYLINKER_NAME, dylinker, 0o100755))
            files.append(("a1260-init", binary, 0o100755))
        empty_dirs = LAUNCHD_EMPTY_DIRS if args.with_launchd_services else (("dev",) if args.stock_root else ())
        add_files(image, files, empty_dirs)
        path.write_bytes(image)
        subprocess.run([args.fsck, "-fn", path], check=True)
        path.replace(args.output)


if __name__ == "__main__":
    main()
