// The ROM's CRC-32 (IEEE, reflected, as zlib's crc32()), in software: apps cannot call the ROM.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len);
#ifdef __cplusplus
}
#endif
