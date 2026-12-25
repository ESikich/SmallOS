#!/usr/bin/env python3

import argparse
import sys
from pathlib import Path


LOADER2_PATCH_KERNEL_LBA = 0x4B4C324C  # "L2LK"
LOADER2_PATCH_KERNEL_SECTORS = 0x4B53324C  # "L2SK"
LOADER2_PATCH_FS_LBA = 0x464C324C  # "L2LF"
LOADER2_PATCH_FS_SECTORS = 0x4653324C  # "L2SF"


def read_bytes(path: Path) -> bytes:
    return path.read_bytes()


def expect(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def u32_le(data: bytes, offset: int) -> int:
    return (
        data[offset + 0]
        | (data[offset + 1] << 8)
        | (data[offset + 2] << 16)
        | (data[offset + 3] << 24)
    )


def patch_u32_le(buf: bytearray, offset: int, value: int) -> None:
    buf[offset + 0] = value & 0xFF
    buf[offset + 1] = (value >> 8) & 0xFF
    buf[offset + 2] = (value >> 16) & 0xFF
    buf[offset + 3] = (value >> 24) & 0xFF


def write_partition_entry(buf: bytearray, offset: int, bootable: int, ptype: int,
                          lba_start: int, sectors: int) -> None:
    buf[offset + 0] = bootable
    buf[offset + 1] = 0
    buf[offset + 2] = 0
    buf[offset + 3] = 0
    buf[offset + 4] = ptype
    buf[offset + 5] = 0
    buf[offset + 6] = 0
    buf[offset + 7] = 0
    patch_u32_le(buf, offset + 8, lba_start)
    patch_u32_le(buf, offset + 12, sectors)


def patch_loader2_layout(buf: bytearray, kernel_lba: int, kernel_sectors: int,
                         fs_lba: int, fs_sectors: int) -> None:
    matches = []
    for off in range(0, len(buf) - 15):
        if (
            u32_le(buf, off + 0) == LOADER2_PATCH_KERNEL_LBA
            and u32_le(buf, off + 4) == LOADER2_PATCH_KERNEL_SECTORS
            and u32_le(buf, off + 8) == LOADER2_PATCH_FS_LBA
            and u32_le(buf, off + 12) == LOADER2_PATCH_FS_SECTORS
        ):
            matches.append(off)

    expect(len(matches) == 1, f"expected one loader2 layout patch slot, found {len(matches)}")
    off = matches[0]
    patch_u32_le(buf, off + 0, kernel_lba)
    patch_u32_le(buf, off + 4, kernel_sectors)
    patch_u32_le(buf, off + 8, fs_lba)
    patch_u32_le(buf, off + 12, fs_sectors)


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify the final bootable image layout.")
    parser.add_argument("--image", type=Path, required=True)
    parser.add_argument("--boot", type=Path, required=True)
    parser.add_argument("--loader2", type=Path, required=True)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--fs", type=Path, required=True)
    parser.add_argument("--sector-size", type=int, required=True)
    parser.add_argument("--loader-size", type=int, required=True)
    parser.add_argument("--kernel-load-addr", type=lambda s: int(s, 0), default=None)
    parser.add_argument("--reserved-before", type=lambda s: int(s, 0), default=None)
    parser.add_argument("--fs-room-mb", type=int, default=0)
    parser.add_argument("--boot-partition-table-offset", type=int, required=True)
    parser.add_argument("--boot-partition-entry-size", type=int, required=True)
    args = parser.parse_args()

    image = read_bytes(args.image)
    boot = bytearray(read_bytes(args.boot))
    loader2 = bytearray(read_bytes(args.loader2))
    kernel = read_bytes(args.kernel)
    fs = read_bytes(args.fs)

    expect(len(boot) == args.sector_size, f"boot.bin must be {args.sector_size} bytes")
    expect(len(loader2) == args.loader_size,
           f"loader2.bin must be {args.loader_size} bytes")
    expect(len(loader2) % args.sector_size == 0, "loader2.bin must be sector-aligned")
    expect(args.boot_partition_table_offset + 2 * args.boot_partition_entry_size <= args.sector_size,
           "boot partition table must fit inside the boot sector")

    loader2_sectors = len(loader2) // args.sector_size
    kernel_lba = 1 + loader2_sectors
    kernel_padded_size = ((len(kernel) + args.sector_size - 1) // args.sector_size) * args.sector_size
    kernel_pad = kernel_padded_size - len(kernel)
    kernel_sectors = kernel_padded_size // args.sector_size
    fs_lba = kernel_lba + kernel_sectors
    fs_sectors = len(fs) // args.sector_size
    room = args.fs_room_mb << 20

    if args.kernel_load_addr is not None and args.reserved_before is not None:
        kernel_end = args.kernel_load_addr + len(kernel)
        expect(kernel_end <= args.reserved_before,
               f"kernel image overlaps reserved loader memory: "
               f"end 0x{kernel_end:x} > 0x{args.reserved_before:x}")

    expected_size = args.sector_size + len(loader2) + kernel_padded_size + len(fs) + room
    expect(len(image) == expected_size,
           f"image size mismatch: expected {expected_size}, got {len(image)}")

    write_partition_entry(boot, args.boot_partition_table_offset + 0 * args.boot_partition_entry_size,
                          0x80, 0x83, kernel_lba, kernel_sectors)
    write_partition_entry(boot, args.boot_partition_table_offset + 1 * args.boot_partition_entry_size,
                          0x00, 0x83, fs_lba, fs_sectors + room // args.sector_size)
    patch_loader2_layout(loader2, kernel_lba, kernel_sectors, fs_lba, fs_sectors)
    expect(image[:len(boot)] == boot, "boot sector bytes do not match patched boot.bin")
    expect(image[args.sector_size:args.sector_size + len(loader2)] == loader2,
           "loader2 bytes do not match loader2.bin")
    expect(image[kernel_lba * args.sector_size:
                 kernel_lba * args.sector_size + len(kernel)] == kernel,
           "kernel bytes do not match kernel.bin at the expected LBA")
    expect(image[kernel_lba * args.sector_size + len(kernel):
                 kernel_lba * args.sector_size + kernel_padded_size] == b"\x00" * kernel_pad,
           "kernel padding bytes are not zero")

    fs_offset = fs_lba * args.sector_size
    expect(image[fs_offset:fs_offset + len(fs)] == fs,
           "filesystem image bytes do not match at the expected LBA")

    print("image layout ok")
    print(f"  image size          = {len(image)} bytes")
    print(f"  loader2 sectors     = {loader2_sectors}")
    print(f"  kernel start LBA    = {kernel_lba}")
    print(f"  kernel sectors      = {kernel_sectors}")
    if args.kernel_load_addr is not None:
        print(f"  kernel memory end   = 0x{args.kernel_load_addr + len(kernel):x}")
    print(f"  ext2 start LBA      = {fs_lba}")
    print(f"  kernel padded bytes = {kernel_padded_size}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except ValueError as exc:
        print(f"image layout check failed: {exc}", file=sys.stderr)
        raise SystemExit(1)
