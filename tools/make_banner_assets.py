"""Generate placeholder banner assets (PNG + WAV) for .cia builds.

Outputs:
  * A 256x128 solid-colour PNG.
  * A 1-second silent mono 16-bit WAV @ 22050 Hz.

These are intentionally minimal -- real banner art can replace them later
without changing the build pipeline. Uses only Python stdlib so it runs in
any venv without extra dependencies.
"""
from __future__ import annotations

import argparse
import struct
import sys
import wave
import zlib
from pathlib import Path

# Solid dark navy that matches the splash background colour.
_BANNER_RGB = (0x08, 0x08, 0x18)
_BANNER_W = 256
_BANNER_H = 128

# Silent WAV: 1 second of mono 16-bit silence at 22050 Hz.
_WAV_RATE = 22050
_WAV_SECS = 1


def _png_chunk(tag: bytes, data: bytes) -> bytes:
    return (
        struct.pack(">I", len(data))
        + tag
        + data
        + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    )


def write_solid_png(path: Path, w: int, h: int, rgb: tuple[int, int, int]) -> None:
    """Write a solid-colour PNG of size *w*x*h* at *path*."""
    sig = b"\x89PNG\r\n\x1a\n"
    # IHDR: width, height, bit-depth=8, colour-type=2 (RGB), compression=0,
    # filter=0, interlace=0.
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    row = b"\x00" + bytes(rgb) * w  # 0 = filter "None" prefix per scanline
    raw = row * h
    idat = zlib.compress(raw, level=9)
    path.write_bytes(sig + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", idat) + _png_chunk(b"IEND", b""))


def write_silent_wav(path: Path, rate: int, secs: int) -> None:
    """Write *secs* seconds of mono 16-bit silence at *rate* Hz to *path*."""
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(b"\x00\x00" * (rate * secs))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-png", type=Path, required=True)
    parser.add_argument("--out-wav", type=Path, required=True)
    args = parser.parse_args(argv)

    args.out_png.parent.mkdir(parents=True, exist_ok=True)
    args.out_wav.parent.mkdir(parents=True, exist_ok=True)

    write_solid_png(args.out_png, _BANNER_W, _BANNER_H, _BANNER_RGB)
    write_silent_wav(args.out_wav, _WAV_RATE, _WAV_SECS)

    print(f"wrote {args.out_png} ({args.out_png.stat().st_size} bytes)")
    print(f"wrote {args.out_wav} ({args.out_wav.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
