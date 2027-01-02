# GeekMagic Loader

A small standalone firmware to switch between firmwares on the SmallTV Ultra (ESP8266) without opening it. It fits in the stock updater, then its own page installs a firmware image, a LittleFS image or both.

> **Not tested on a real device yet.** Keep a full backup and a USB-TTL adapter at hand, see [backup](../backup/readme.md).

## Use

1. Upload the loader's `firmware.bin` in the update page of the firmware that is running.
2. Join the open Wi-Fi network `GeekMagic-Loader` and open `http://192.168.4.1`.
3. Choose the firmware, the filesystem or both, and press **Install**. The filesystem is always written first.
4. Do not unplug the device until the new firmware starts.

| Target | Firmware | Filesystem |
|---|---|---|
| Open Firmware | `firmware.bin` | `littlefs-smartTV.bin` |
| Stock | `firmware.bin` from `split_backup.py` | `littlefs.bin` from `split_backup.py` |

For the way back to stock, split your own full backup into the two images:

```bash
python3 loader/split_backup.py backup.bin stock
```

A backup may contain private data, such as Wi-Fi credentials. Do not share it or the files made from it.

The network is open and the loader checks the integrity of the files, not who sent them. Use it in a place you trust, only for the time needed.

## Flash layout

| Address | Content |
|---|---|
| `0x000000` | loader, about 300 KB |
| up to `0x100000` | new firmware, staged until the reboot |
| `0x100000`, `0x200000` or `0x300000` | filesystem, up to `0x3FA000` |
| `0x3FA000` and above | EEPROM and Wi-Fi calibration, never written |

The loader is built with the `4m3m` layout, so the staged firmware never overlaps any of these filesystems. The start of a filesystem is not chosen by hand: it comes from the block count in the image's own superblock.

## Checks

- **Firmware:** ESP8266 header, size and the CRC-32 that the build stores in the image. After staging, the image is read back from the flash and the CRC-32 is checked again before the reboot. Compressed files are refused.
- **Filesystem:** LittleFS header, layout and exact file size before anything is erased. Each sector is read back after writing, and the CRC-32 of the file computed by the browser must match. With `curl`, send it in the `X-CRC32` header (optional).

The loader cannot tell if a firmware and a filesystem belong together.

## If something is interrupted

| When | Result |
|---|---|
| Firmware upload | Nothing changed, the loader keeps running |
| Filesystem write | The filesystem is incomplete, the loader keeps running and can write it again |
| Final copy, reset without power loss | The boot loader copies again. Safe for firmwares up to 512 KB, larger ones may already have overwritten the staged copy |
| Final copy, power loss | **The device may not boot anymore and needs UART.** The copy command is only kept in RTC memory |

## Build and test

```bash
pio run -d loader
sh loader/test/run.sh firmware.bin littlefs.bin
```

The host test compiles the real source against a fake core with a simulated 4 MB flash. It uploads good and damaged images and checks that nothing outside the expected area changes.

## Credits

Written by Davi Mattos ([davicorrea0](https://github.com/davicorrea0)), adapted from the [SmallTV Pomo Desk loader](https://github.com/davicorrea0/smalltv-pomodoro/tree/main/loader), GPL-3.0. Its minimal upload server started from [smalltv-mod](https://github.com/giovi321/smalltv-mod), WTFPL v2. The font is from Adafruit GFX, BSD, with the notice in `src/font.h`.
