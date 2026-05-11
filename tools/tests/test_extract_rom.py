"""Tests for tools/extract_rom.py."""
from __future__ import annotations

import hashlib
import tempfile
from pathlib import Path

import pytest

from tools.extract_rom import EXPECTED_SHA256, RomValidationError, validate_rom


def _write_bytes(path: Path, data: bytes) -> None:
    path.write_bytes(data)


def test_validate_rom_accepts_matching_hash(tmp_path: Path) -> None:
    fake_rom = tmp_path / "fake.sfc"
    _write_bytes(fake_rom, b"\x00" * 32)
    fake_hash = hashlib.sha256(b"\x00" * 32).hexdigest()
    # Should not raise when we pass an explicit expected hash that matches.
    validate_rom(fake_rom, expected_sha256=fake_hash)


def test_validate_rom_rejects_mismatched_hash(tmp_path: Path) -> None:
    fake_rom = tmp_path / "fake.sfc"
    _write_bytes(fake_rom, b"\x01" * 32)
    with pytest.raises(RomValidationError) as exc:
        validate_rom(fake_rom, expected_sha256="0" * 64)
    assert "SHA-256 mismatch" in str(exc.value)


def test_validate_rom_rejects_missing_file(tmp_path: Path) -> None:
    missing = tmp_path / "nope.sfc"
    with pytest.raises(RomValidationError) as exc:
        validate_rom(missing)
    assert "not found" in str(exc.value).lower()


def test_expected_sha256_is_lowercase_hex_64_chars() -> None:
    assert len(EXPECTED_SHA256) == 64
    assert EXPECTED_SHA256 == EXPECTED_SHA256.lower()
    int(EXPECTED_SHA256, 16)  # raises if not hex


def test_extract_header_writes_21_bytes(tmp_path: Path) -> None:
    from tools.extract_rom import extract_internal_header

    fake_rom = tmp_path / "fake.sfc"
    # 32 KB so offset 0x7FC0 is in range; fill header region with known bytes.
    data = bytearray(b"\x00" * 0x8000)
    for i in range(21):
        data[0x7FC0 + i] = (0x41 + i) & 0xFF  # 'A', 'B', 'C', ...
    fake_rom.write_bytes(bytes(data))

    out_dir = tmp_path / "out"
    out_dir.mkdir()
    out_file = extract_internal_header(fake_rom, out_dir)

    assert out_file == out_dir / "snes_header.bin"
    assert out_file.read_bytes() == bytes(range(0x41, 0x41 + 21))


def test_extract_header_rejects_too_short(tmp_path: Path) -> None:
    from tools.extract_rom import extract_internal_header

    fake_rom = tmp_path / "tiny.sfc"
    fake_rom.write_bytes(b"\x00" * 0x100)  # way smaller than 0x8000
    out_dir = tmp_path / "out"
    out_dir.mkdir()
    with pytest.raises(RomValidationError):
        extract_internal_header(fake_rom, out_dir)
