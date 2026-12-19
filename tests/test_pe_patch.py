"""Unit tests for tools/pe/w737-pe-patch.py (compatible with both pytest and unittest)."""

from __future__ import annotations

import gzip
import importlib.util
import pathlib
import struct
import tempfile
import unittest

TOOL_PATH = pathlib.Path(__file__).resolve().parent.parent / "tools" / "pe" / "w737-pe-patch.py"
if not TOOL_PATH.is_file():
    # Fallback when copied flat into a temporary verification directory on the tablet.
    TOOL_PATH = pathlib.Path(__file__).resolve().parent / "w737-pe-patch.py"

SPEC = importlib.util.spec_from_file_location("w737_pe_patch", TOOL_PATH)
assert SPEC is not None and SPEC.loader is not None
pe_mod = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(pe_mod)


def make_synthetic_pe(
    *,
    e_lfanew: int = 0x40,
    machine: int = 0xAA64,
    opt_magic: int = 0x020B,
    opt_size: int = 0xA0,
    checksum: int = 0x0241BEAA,
    dll_characteristics: int = 0x0100,
    num_rva: int = 6,
    cert_va: int = 0x0240BA00,
    cert_size: int = 0x000005C0,
    tail_bytes: bytes = b"\x30\x82\x05\xbcSIGN_PAYLOAD_END",
) -> bytes:
    """Build a minimal synthetic ARM64 PE32+ image modeled after live W737 kernels."""
    total_size = max(e_lfanew + 24 + opt_size + 64, 512) + len(tail_bytes)
    buf = bytearray(total_size)
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, e_lfanew)
    buf[e_lfanew : e_lfanew + 4] = b"PE\x00\x00"
    struct.pack_into("<HH", buf, e_lfanew + 4, machine, 2)
    struct.pack_into("<HH", buf, e_lfanew + 20, opt_size, 0x0206)
    struct.pack_into("<H", buf, e_lfanew + 24, opt_magic)
    struct.pack_into("<I", buf, e_lfanew + 88, checksum)
    struct.pack_into("<HH", buf, e_lfanew + 92, 10, dll_characteristics)
    struct.pack_into("<I", buf, e_lfanew + 132, num_rva)
    if num_rva > 4 and opt_size >= 152:
        struct.pack_into("<II", buf, e_lfanew + 168, cert_va, cert_size)
    buf[total_size - len(tail_bytes) :] = tail_bytes
    return bytes(buf)


class TestW737PePatch(unittest.TestCase):
    def test_rejects_non_mz(self) -> None:
        bad = b"\x7fELF" + b"\x00" * 512
        with self.assertRaises(ValueError):
            pe_mod.patch_pe(bad)
        self.assertTrue(pe_mod.check_pe(bad))

    def test_rejects_bad_pe_signature(self) -> None:
        raw = bytearray(make_synthetic_pe())
        raw[0x40:0x44] = b"NE\x00\x00"
        with self.assertRaises(ValueError):
            pe_mod.patch_pe(bytes(raw))
        self.assertTrue(pe_mod.check_pe(bytes(raw)))

    def test_rejects_non_arm64_machine(self) -> None:
        x64_pe = make_synthetic_pe(machine=0x8664)
        with self.assertRaises(ValueError):
            pe_mod.patch_pe(x64_pe)
        self.assertTrue(pe_mod.check_pe(x64_pe))

    def test_rejects_pe32_magic(self) -> None:
        pe32 = make_synthetic_pe(opt_magic=0x010B)
        with self.assertRaises(ValueError):
            pe_mod.patch_pe(pe32)
        self.assertTrue(pe_mod.check_pe(pe32))

    def test_zeroes_checksum_dllchar_and_cert_dir_dynamic_lfanew(self) -> None:
        for lfanew in (0x40, 0x80):
            raw = make_synthetic_pe(e_lfanew=lfanew)
            self.assertEqual(len(pe_mod.check_pe(raw)), 3)

            patched = pe_mod.patch_pe(raw)
            self.assertEqual(pe_mod.check_pe(patched), [])
            info = pe_mod.inspect_pe(patched)
            self.assertEqual(info["e_lfanew"], lfanew)
            self.assertEqual(info["checksum"], 0)
            self.assertEqual(info["dll_characteristics"], 0)
            self.assertEqual(info["cert_va"], 0)
            self.assertEqual(info["cert_size"], 0)

    def test_preserves_trailing_cert_bytes_and_exact_file_size(self) -> None:
        tail = b"PKCS7_CERT_BYTES_MUST_NOT_BE_TRUNCATED_1234"
        raw = make_synthetic_pe(tail_bytes=tail)
        patched = pe_mod.patch_pe(raw)
        self.assertEqual(len(patched), len(raw))
        self.assertTrue(patched.endswith(tail))

    def test_nrva_le_4_leaves_bytes_at_pe_168_untouched(self) -> None:
        raw = bytearray(make_synthetic_pe(num_rva=4, opt_size=0x90))
        sentinel = b"\xde\xad\xbe\xef\xca\xfe\xba\xbe"
        raw[0x40 + 168 : 0x40 + 176] = sentinel
        patched = pe_mod.patch_pe(bytes(raw))
        self.assertEqual(pe_mod.check_pe(patched), [])
        self.assertEqual(patched[0x40 + 168 : 0x40 + 176], sentinel)

    def test_idempotent_double_patch(self) -> None:
        raw = make_synthetic_pe()
        once = pe_mod.patch_pe(raw)
        twice = pe_mod.patch_pe(once)
        self.assertEqual(once, twice)
        self.assertEqual(pe_mod.check_pe(twice), [])

    def test_gunzips_image_gz_and_check_rejects_compressed(self) -> None:
        raw = make_synthetic_pe()
        gz = gzip.compress(raw)
        self.assertTrue(pe_mod.check_pe(gz))
        patched = pe_mod.patch_pe(gz)
        self.assertEqual(patched, pe_mod.patch_pe(raw))
        self.assertEqual(pe_mod.check_pe(patched), [])

    def test_cli_patch_check_and_unpatched_rejection(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            src = root / "Image"
            dst = root / "Image.efi"
            src.write_bytes(make_synthetic_pe())

            self.assertEqual(pe_mod.main(["check", str(src)]), 1)
            self.assertEqual(pe_mod.main(["patch", str(src), str(dst)]), 0)
            self.assertEqual(pe_mod.main(["check", str(dst)]), 0)
            self.assertEqual(pe_mod.main(["dump", str(dst)]), 0)
            # In-place idempotency check
            before = dst.read_bytes()
            self.assertEqual(pe_mod.main(["patch", "--in-place", str(dst)]), 0)
            self.assertEqual(dst.read_bytes(), before)


if __name__ == "__main__":
    unittest.main()
