# ESP flashing: protocol notes

The flasher talks to the target's **ROM bootloader** directly, like
`esptool --no-stub write-flash`. Everything in `src/espflash/rom_loader.cpp` and
`chips.cpp` was taken from esptool 5.x (`esptool/loader.py`, `esptool/targets/*.py`) and
esp-pylib's reset sequences.

## Packets

SLIP-framed (`0xC0 … 0xC0`, escapes `0xDB 0xDC` / `0xDB 0xDD`).
Request: `00 op len16 chk32 data`; response: `01 op len16 val32 data`, where `data` ends with
status bytes (`status, error, 0, 0` from the ROM). `chk` is the XOR of the payload seeded
with `0xEF` (only used by `FLASH_DATA`).

| Op | Name | Notes |
| --- | --- | --- |
| 0x08 | SYNC | `07 07 12 20` + 32×`55`; ROM answers 8 times |
| 0x0A / 0x09 | READ_REG / WRITE_REG | WRITE_REG = addr, value, mask, delay_us |
| 0x14 | GET_SECURITY_INFO | 20 bytes; chip id at offset 12 (S3 and later). S2: 12 bytes. ESP32: unsupported |
| 0x0D | SPI_ATTACH | ROM takes 8 bytes (hspi_arg + "is legacy") |
| 0x0B | SPI_SET_PARAMS | id, total size, 64K, 4K, 256, 0xFFFF |
| 0x0F | CHANGE_BAUDRATE | new baud, 0 (ROM). ESP32 needs a crystal-calibration pre-scale |
| 0x02 | FLASH_BEGIN | erase size, blocks, block size (0x400), offset [, encrypted=0 on all but ESP32] |
| 0x03 | FLASH_DATA | len, seq, 0, 0 + block padded to 0x400 with 0xFF |
| 0x13 | SPI_FLASH_MD5 | addr, size, 0, 0 → 32 ASCII hex chars |
| 0x04 | FLASH_END | 0 = reboot, 1 = run app |

## Chip detection

1. `GET_SECURITY_INFO`; if it returns a chip id, look it up (S3 = 9, C3 = 5, C6 = 13, …).
2. Otherwise read the magic at `0x40001000` (ESP32 `0x00F01D83`, S2 `0x000007C6`).

## Reset sequences

`true` = asserted = pin pulled **low** on the target.

- **UART bridge** (esptool's `UnixTightReset`): `(DTR,RTS)` = (0,0) (1,1) (0,1) wait 100 ms
  (1,0) wait 50 ms (alternating with 550 ms on retries) (0,0).
- **USB-Serial/JTAG** (`USBJTAGSerialReset`): (0,0) wait (1,0) wait (1,1) (0,1) wait (0,0).
  Afterwards the RTC watchdog is disabled and the super-watchdog set to auto-feed, as esptool
  does; otherwise the chip resets itself mid-flash.
- **Hard reset after flashing**: pulse RTS. On S2/S3 the "force download boot" bit in
  `RTC_CNTL_OPTION1` is cleared first so the chip doesn't come back up in the bootloader.

## Deliberate simplifications (compared with esptool)

- **No flasher stub, no compression.** The ROM erases each region up front and writes 1 KB
  uncompressed blocks. Slower than esptool's default (expect very roughly 30–90 s per MB at
  921600 baud, mostly erase time) but there's much less that can go wrong.
- **Flash size is not detected.** `SPI_SET_PARAMS` gets 16 MB, which only widens the ROM's
  bounds check; images built for the target always fit. Writing an image larger than the
  real chip would wrap around without an error.
- **No secure download mode, no flash encryption.**

## USB-serial bridges

Request layouts follow the Linux drivers: `cdc-acm.c`, `cp210x.c`, `ch341.c`
(`ch341_get_divisor`, version-dependent bit 7 / LCR write), `ftdi_sio.c`
(232BM and 2232H divisors; every IN packet starts with 2 status bytes). They are generated in
`src/espflash/usb_bridge.cpp` and unit-tested.
