#!/usr/bin/env python3
"""Split a full 4 MB flash backup into the two images the loader takes: firmware and filesystem.

Usage: python3 split_backup.py backup.bin [output-folder]
"""
import binascii
import struct
import sys
from pathlib import Path

FLASH_SIZE = 0x400000
FS_END = 0x3FA000
FS_BLOCK = 8192
FS_STARTS = (0x100000, 0x200000, 0x300000)
REVERSED = bytes(int(f"{i:08b}"[::-1], 2) for i in range(256))


def esp_crc32(data):
    """CRC-32 as used by the ESP8266 core: not reflected, no final XOR"""
    crc = binascii.crc32(data.translate(REVERSED)) ^ 0xFFFFFFFF
    return int(f"{crc:032b}"[::-1], 2)


def firmware(flash):
    size, crc = struct.unpack_from("<II", flash, 4112)
    if flash[0] != 0xE9 or flash[4096] != 0xE9 or not 4120 <= size <= FS_STARTS[0]:
        raise ValueError("no ESP8266 Arduino firmware at the start of the backup")
    # The updater rewrites the flash mode (byte 2) for the chip, which the stored CRC does not cover: find the original
    for mode in (flash[2], 0, 1, 2, 3):
        image = flash[:2] + bytes([mode]) + flash[3:size]
        if esp_crc32(image[:4112] + bytes(8) + image[4120:]) == crc:
            return image
    raise ValueError("firmware CRC mismatch, the backup is damaged")


def filesystem(flash):
    for start in FS_STARTS:
        block, count = struct.unpack_from("<II", flash, start + 24)
        if flash[start + 8:start + 16] == b"littlefs" and block == FS_BLOCK and start + block * count == FS_END:
            return start, flash[start:FS_END]
    raise ValueError("no LittleFS filesystem found")


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    flash = Path(sys.argv[1]).read_bytes()
    folder = Path(sys.argv[2] if len(sys.argv) == 3 else ".")
    if len(flash) != FLASH_SIZE:
        sys.exit(f"expected a {FLASH_SIZE} byte backup, got {len(flash)}")
    try:
        app = firmware(flash)
        start, files = filesystem(flash)
    except ValueError as error:
        sys.exit(str(error))
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "firmware.bin").write_bytes(app)
    (folder / "littlefs.bin").write_bytes(files)
    print(f"firmware.bin: {len(app)} bytes, CRC ok")
    print(f"littlefs.bin: {len(files)} bytes, starts at 0x{start:X}")


if __name__ == "__main__":
    main()
