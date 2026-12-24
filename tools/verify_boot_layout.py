#!/usr/bin/env python3

import argparse
import re
import sys
from pathlib import Path


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def parse_int_literal(token: str) -> int:
    return int(token.rstrip("uUlL"), 0)


def parse_equ(text: str, name: str) -> int:
    patterns = [
        rf"^{re.escape(name)}[ \t]+equ[ \t]+([^\s;]+)",
        rf"^%define[ \t]+{re.escape(name)}[ \t]+([^\s;]+)",
        rf"^#define[ \t]+{re.escape(name)}[ \t]+([^\s;]+)",
    ]
    for pattern in patterns:
        m = re.search(pattern, text, re.MULTILINE)
        if m:
            token = m.group(1)
            return parse_int_literal(token)
    raise ValueError(f"missing constant: {name}")


def expect(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify the custom boot layout contract.")
    parser.add_argument("--boot-asm", type=Path, required=True)
    parser.add_argument("--loader2-asm", type=Path, required=True)
    parser.add_argument("--memory-h", type=Path, required=True)
    parser.add_argument("--boot-bin", type=Path, required=True)
    parser.add_argument("--loader2-bin", type=Path, required=True)
    parser.add_argument("--kernel-bin", type=Path, required=True)
    parser.add_argument("--loader2-gen", type=Path, required=True)
    args = parser.parse_args()

    boot_asm = read_text(args.boot_asm)
    loader2_asm = read_text(args.loader2_asm)
    memory_h = read_text(args.memory_h)
    loader2_gen = read_text(args.loader2_gen)

    boot_sector_size = parse_equ(boot_asm, "BOOT_SECTOR_SIZE")
    loader2_segment = parse_equ(boot_asm, "LOADER2_SEGMENT")
    loader2_offset = parse_equ(boot_asm, "LOADER2_OFFSET")
    loader2_sectors = parse_equ(boot_asm, "LOADER2_SECTORS")
    partition_table_offset = parse_equ(boot_asm, "MBR_PARTITION_TABLE_OFFSET")
    partition_entry_size = parse_equ(boot_asm, "MBR_PARTITION_ENTRY_SIZE")
    kernel_offset = parse_equ(loader2_asm, "KERNEL_OFFSET")
    loader2_size_bytes = parse_equ(loader2_asm, "LOADER2_SIZE_BYTES")
    stage2_stack_top = parse_equ(loader2_gen, "STAGE2_STACK_TOP")
    stage2_stack_top_32 = parse_equ(loader2_gen, "STAGE2_STACK_TOP_32")
    kernel_boot_stack_top = parse_equ(memory_h, "KERNEL_BOOT_STACK_TOP")

    loader2_load_addr = (loader2_segment << 4) + loader2_offset
    stage2_stack_top_phys = loader2_load_addr + stage2_stack_top
    expected_stage2_stack_top = 0xFF00
    expected_stage2_stack_top_32 = 0x3FF000
    expected_kernel_boot_stack_top = 0x3FF000

    expect(boot_sector_size == 512, f"BOOT_SECTOR_SIZE must be 512, got {boot_sector_size}")
    expect(kernel_offset == 0x1000, f"KERNEL_OFFSET must be 0x1000, got 0x{kernel_offset:x}")
    expect(kernel_boot_stack_top == expected_kernel_boot_stack_top,
           f"KERNEL_BOOT_STACK_TOP must be 0x{expected_kernel_boot_stack_top:x}, got 0x{kernel_boot_stack_top:x}")
    expect(partition_table_offset + 2 * partition_entry_size <= boot_sector_size,
           "partition table must fit inside the boot sector")
    expect(stage2_stack_top is None or stage2_stack_top == expected_stage2_stack_top,
           f"stage2 stack top must be 0x{expected_stage2_stack_top:x}")
    expect(stage2_stack_top_32 is None or stage2_stack_top_32 == expected_stage2_stack_top_32,
           f"stage2 32-bit stack top must be 0x{expected_stage2_stack_top_32:x}")
    boot_bin_size = args.boot_bin.stat().st_size
    loader2_bin_size = args.loader2_bin.stat().st_size
    kernel_bin_size = args.kernel_bin.stat().st_size
    kernel_sectors = (kernel_bin_size + boot_sector_size - 1) // boot_sector_size
    kernel_load_end = kernel_offset + kernel_sectors * boot_sector_size
    bounce_addr = parse_equ(loader2_asm, "RAMDISK_BOUNCE_SEG") << 4
    expect(bounce_addr + 65536 <= loader2_load_addr,
           "BIOS disk transfer buffer overlaps stage 2")
    kernel_limit = min(loader2_load_addr, stage2_stack_top_phys, bounce_addr)
    max_kernel_sectors = (kernel_limit - kernel_offset) // boot_sector_size
    max_kernel_size = max_kernel_sectors * boot_sector_size

    expect(boot_bin_size == 512, f"boot.bin must be 512 bytes, got {boot_bin_size}")
    expect(loader2_bin_size == loader2_size_bytes,
           f"loader2.bin must be {loader2_size_bytes} bytes, got {loader2_bin_size}")
    expect(kernel_bin_size > 0, "kernel.bin must not be empty")
    expect(kernel_load_end <= kernel_limit,
           f"kernel.bin padded load end 0x{kernel_load_end:x} would reach "
           f"loader2/stack limit 0x{kernel_limit:x}; max padded kernel size is "
           f"{max_kernel_size} bytes")
    expect(loader2_sectors * boot_sector_size == loader2_size_bytes,
           "boot sector LOADER2_SECTORS must match LOADER2_SIZE_BYTES")
    expect("jmp dword CODE_SEG:init_pm" in loader2_asm,
           "loader2.asm must use a 32-bit far jump into init_pm")
    expect(f"[org 0x{loader2_load_addr:x}]" in loader2_asm,
           f"loader2.asm must be assembled with org 0x{loader2_load_addr:x}")

    print("boot layout ok")
    print(f"  boot sector size    = {boot_sector_size}")
    print(f"  loader2 load addr   = 0x{loader2_load_addr:x}")
    print(f"  loader2 size        = {loader2_size_bytes} bytes")
    print(f"  loader2 sectors     = {loader2_sectors}")
    print(f"  kernel offset       = 0x{kernel_offset:x}")
    print(f"  kernel size         = {kernel_bin_size} bytes ({kernel_sectors} sectors padded)")
    print(f"  kernel load end     = 0x{kernel_load_end:x} (limit 0x{kernel_limit:x})")
    print(f"  kernel headroom     = {kernel_limit - kernel_load_end} bytes")
    print(f"  stage2 stack top    = 0x{stage2_stack_top:x} (phys 0x{stage2_stack_top_phys:x})")
    print(f"  kernel boot stack   = 0x{kernel_boot_stack_top:x}")
    print(f"  partition table off = {partition_table_offset}")
    print(f"  partition entry sz  = {partition_entry_size}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except ValueError as exc:
        print(f"boot layout check failed: {exc}", file=sys.stderr)
        raise SystemExit(1)
