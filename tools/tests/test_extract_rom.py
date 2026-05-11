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
