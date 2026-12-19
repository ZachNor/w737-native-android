#!/usr/bin/env python3
"""w737-pe-patch.py - Mandatory ARM64 UEFI PE64 header patcher & checker for SM-W737PZ.

UEFI P02AHF.005 on Samsung Galaxy Book2 hard-powers-off when loading ARM64 Linux EFI
images that carry a non-zero CheckSum, non-zero DllCharacteristics (such as NX_COMPAT
0x0100), or a non-zero PE Certificate DataDirectory[4].

Verified byte-for-byte against live booting /boot/efi/w737-boot/vmlinuz and
/boot/efi/w737-boot/vmlinuz.stock on SM-W737PZ:
  - Input must decompress (if gzip) to an ARM64 PE32+ image starting with 'MZ'.
  - pe = u32_le @ 0x3C; require 'PE\\0\\0' @ pe, Machine u16_le @ pe+4 == 0xAA64,
    OptMagic u16_le @ pe+24 == 0x020B.
  - Zero u32_le @ pe+88  (OptionalHeader.CheckSum)
  - Zero u16_le @ pe+94  (OptionalHeader.DllCharacteristics, incl. NX_COMPAT 0x0100)
  - If u32_le @ pe+132 (NumberOfRvaAndSizes) > 4:
      zero u32_le, u32_le @ pe+168 (DataDirectory[4] Certificate VA, Size)
    without truncating any trailing certificate bytes in the file.
"""

from __future__ import annotations

import argparse
import gzip
import json
import os
import pathlib
import struct
import sys
import tempfile

GZIP_MAGIC = b"\x1f\x8b"
MZ_MAGIC = b"MZ"
PE_SIGNATURE = b"PE\x00\x00"
MACHINE_ARM64 = 0xAA64
OPT_MAGIC_PE32PLUS = 0x020B

OFF_E_LFANEW = 0x3C
PE_OFF_MACHINE = 4
PE_OFF_NUM_SECTIONS = 6
PE_OFF_OPT_SIZE = 20
PE_OFF_CHARACTERISTICS = 22
PE_OFF_OPT_MAGIC = 24
PE_OFF_CHECKSUM = 88
PE_OFF_SUBSYSTEM = 92
PE_OFF_DLL_CHARACTERISTICS = 94
PE_OFF_NUM_RVA_SIZES = 132
PE_OFF_CERT_DIR = 168  # DataDirectory[4]: VirtualAddress (u32), Size (u32)

MIN_OPT_SIZE_FIXED = 112  # OptionalHeader64 up through NumberOfRvaAndSizes
MIN_OPT_SIZE_CERT_DIR = 152  # 112 + 5 * 8 bytes (through DataDirectory[4])


def is_gzip(data: bytes) -> bool:
    return len(data) >= 2 and data[:2] == GZIP_MAGIC


def inspect_pe(data: bytes) -> dict[str, int]:
    """Validate an uncompressed ARM64 PE32+ header and return parsed header fields."""
    if len(data) < 0x40:
        raise ValueError(f"image too small for DOS header ({len(data)} bytes)")
    if data[:2] != MZ_MAGIC:
        raise ValueError(f"missing MZ magic (got {data[:2]!r})")

    pe = struct.unpack_from("<I", data, OFF_E_LFANEW)[0]
    if pe < 0x40:
        raise ValueError(f"invalid e_lfanew offset 0x{pe:x} (must be >= 0x40)")
    if pe + 24 + MIN_OPT_SIZE_FIXED > len(data):
        raise ValueError(f"truncated PE header at e_lfanew=0x{pe:x} (len={len(data)})")

    sig = data[pe : pe + 4]
    if sig != PE_SIGNATURE:
        raise ValueError(f"missing PE\\0\\0 signature at 0x{pe:x} (got {sig!r})")

    machine, num_sections = struct.unpack_from("<HH", data, pe + PE_OFF_MACHINE)
    if machine != MACHINE_ARM64:
        raise ValueError(f"unsupported PE Machine 0x{machine:04x} (expected ARM64 0x{MACHINE_ARM64:04x})")

    opt_size, characteristics = struct.unpack_from("<HH", data, pe + PE_OFF_OPT_SIZE)
    if opt_size < MIN_OPT_SIZE_FIXED:
        raise ValueError(f"SizeOfOptionalHeader too small: 0x{opt_size:x}")
    if pe + 24 + opt_size > len(data):
        raise ValueError(f"OptionalHeader exceeds image size (pe=0x{pe:x}, opt_size=0x{opt_size:x}, len={len(data)})")

    opt_magic = struct.unpack_from("<H", data, pe + PE_OFF_OPT_MAGIC)[0]
    if opt_magic != OPT_MAGIC_PE32PLUS:
        raise ValueError(f"unsupported OptionalHeader Magic 0x{opt_magic:04x} (expected PE32+ 0x{OPT_MAGIC_PE32PLUS:04x})")

    checksum = struct.unpack_from("<I", data, pe + PE_OFF_CHECKSUM)[0]
    subsystem, dll_characteristics = struct.unpack_from("<HH", data, pe + PE_OFF_SUBSYSTEM)
    num_rva = struct.unpack_from("<I", data, pe + PE_OFF_NUM_RVA_SIZES)[0]

    cert_va = 0
    cert_size = 0
    if num_rva > 4:
        if opt_size < MIN_OPT_SIZE_CERT_DIR or pe + PE_OFF_CERT_DIR + 8 > len(data):
            raise ValueError(
                f"NumberOfRvaAndSizes={num_rva} > 4 but OptionalHeader size 0x{opt_size:x} "
                f"cannot hold DataDirectory[4]"
            )
        cert_va, cert_size = struct.unpack_from("<II", data, pe + PE_OFF_CERT_DIR)

    return {
        "size": len(data),
        "e_lfanew": pe,
        "machine": machine,
        "num_sections": num_sections,
        "opt_size": opt_size,
        "characteristics": characteristics,
        "opt_magic": opt_magic,
        "checksum": checksum,
        "subsystem": subsystem,
        "dll_characteristics": dll_characteristics,
        "num_rva": num_rva,
        "cert_va": cert_va,
        "cert_size": cert_size,
    }


def patch_pe(data: bytes) -> bytes:
    """Decompress if gzip, validate ARM64 PE32+, and zero CheckSum/DllCharacteristics/CertDir."""
    raw = gzip.decompress(data) if is_gzip(data) else data
    info = inspect_pe(raw)
    pe = info["e_lfanew"]

    buf = bytearray(raw)
    struct.pack_into("<I", buf, pe + PE_OFF_CHECKSUM, 0)
    struct.pack_into("<H", buf, pe + PE_OFF_DLL_CHARACTERISTICS, 0)
    if info["num_rva"] > 4:
        struct.pack_into("<II", buf, pe + PE_OFF_CERT_DIR, 0, 0)
    return bytes(buf)


def check_pe(data: bytes) -> list[str]:
    """Return a list of W737 UEFI compatibility violations; empty list means PASS."""
    if is_gzip(data):
        return ["image is still gzip-compressed (must be uncompressed MZ/PE64 for UEFI P02AHF.005)"]
    try:
        info = inspect_pe(data)
    except ValueError as exc:
        return [str(exc)]

    errors: list[str] = []
    if info["checksum"] != 0:
        errors.append(f"non-zero CheckSum 0x{info['checksum']:08x} at pe+88")
    if info["dll_characteristics"] != 0:
        errors.append(f"non-zero DllCharacteristics 0x{info['dll_characteristics']:04x} at pe+94")
    if info["num_rva"] > 4 and (info["cert_va"] != 0 or info["cert_size"] != 0):
        errors.append(
            f"non-zero Certificate DataDirectory[4] (va=0x{info['cert_va']:x}, size=0x{info['cert_size']:x}) at pe+168"
        )
    return errors


def _atomic_write(dest: pathlib.Path, payload: bytes) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{dest.name}.", dir=str(dest.parent))
    tmp_path = pathlib.Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(payload)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_path, dest)
    except BaseException:
        tmp_path.unlink(missing_ok=True)
        raise


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="w737-pe-patch.py",
        description="Patch or verify ARM64 Linux kernel PE64 headers for SM-W737PZ UEFI P02AHF.005.",
    )
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_patch = sub.add_parser("patch", help="Patch an ARM64 Linux Image/Image.gz and verify the output.")
    p_patch.add_argument("input", type=pathlib.Path, help="Input kernel Image or Image.gz")
    p_patch.add_argument("output", type=pathlib.Path, nargs="?", help="Output patched Image.efi path")
    p_patch.add_argument("--in-place", action="store_true", help="Overwrite input path atomically")

    p_check = sub.add_parser("check", help="Gate check: exit 0 iff image is properly patched for W737.")
    p_check.add_argument("input", type=pathlib.Path, help="Kernel image path to verify")

    p_dump = sub.add_parser("dump", help="Print parsed PE64 header fields as JSON.")
    p_dump.add_argument("input", type=pathlib.Path, help="Kernel image path to inspect")

    args = parser.parse_args(argv)

    if args.cmd == "patch":
        if args.output is None and not args.in_place:
            parser.error("provide an output path or pass --in-place")
        dest = args.input if args.output is None else args.output
        try:
            patched = patch_pe(args.input.read_bytes())
        except (OSError, ValueError, gzip.BadGzipFile) as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 1
        issues = check_pe(patched)
        if issues:
            for item in issues:
                print(f"ERROR: post-patch check failed: {item}", file=sys.stderr)
            return 1
        _atomic_write(dest, patched)
        info = inspect_pe(patched)
        print(
            f"PATCHED OK: {dest} (size={info['size']} e_lfanew=0x{info['e_lfanew']:x} "
            f"nrva={info['num_rva']})"
        )
        return 0

    if args.cmd == "check":
        try:
            raw = args.input.read_bytes()
        except OSError as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 1
        issues = check_pe(raw)
        if issues:
            for item in issues:
                print(f"FAIL: {args.input}: {item}", file=sys.stderr)
            return 1
        info = inspect_pe(raw)
        print(
            f"OK: {args.input} (size={info['size']} e_lfanew=0x{info['e_lfanew']:x} "
            f"nrva={info['num_rva']})"
        )
        return 0

    if args.cmd == "dump":
        try:
            raw = args.input.read_bytes()
            gz = is_gzip(raw)
            payload = gzip.decompress(raw) if gz else raw
            info = inspect_pe(payload)
        except (OSError, ValueError, gzip.BadGzipFile) as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 1
        info["gzip"] = int(gz)
        info["issues"] = check_pe(raw)  # type: ignore[assignment]
        print(json.dumps(info, indent=2))
        return 0

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
