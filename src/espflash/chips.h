// Target chip table. Values come from esptool (targets/*.py).
#pragma once

#include <cstdint>

namespace espflash {

enum class ChipId : uint8_t {
    Unknown = 0,
    Esp8266,
    Esp32,
    Esp32S2,
    Esp32S3,
    Esp32C2,
    Esp32C3,
    Esp32C5,
    Esp32C6,
    Esp32C61,
    Esp32H2,
    Esp32P4,
};

// Registers esptool pokes when the target is attached through its built-in
// USB-Serial/JTAG port: the RTC watchdog and super-watchdog are not reset by
// the USB-initiated reset and would otherwise reboot the chip mid-flash.
struct UsbJtagWatchdog {
    uint32_t wdtConfig0;    // 0 = chip has no such quirk / not applicable
    uint32_t wdtWprotect;
    uint32_t swdConf;       // 0 = no super watchdog to feed
    uint32_t swdWprotect;
    uint32_t swdAutoFeedBit;
    uint32_t swdKey;
};

constexpr uint32_t RTC_WDT_KEY = 0x50D83AA1;

struct ChipInfo {
    ChipId id;
    // Name as used by ESP Web Tools manifests' "chipFamily" (e.g. "ESP32-S3").
    const char* family;
    // ROM CHIP_DETECT_MAGIC value at 0x40001000; 0 when the chip is identified
    // by GET_SECURITY_INFO's chip_id instead.
    uint32_t magic;
    // chip_id reported by GET_SECURITY_INFO (also the image header chip id).
    // 0xFFFF when the chip has none (ESP8266, ESP32, ESP32-S2).
    uint16_t securityChipId;
    // chip_id field in the app/bootloader image header (byte 12-13).
    uint16_t imageChipId;
    // ROM FLASH_BEGIN takes a 5th "encrypted write" word (everything but ESP8266/ESP32).
    bool romFlashBeginHasEncryptFlag;
    // ROM implements SPI_FLASH_MD5 (everything but ESP8266).
    bool romSupportsMd5;
    // Where the 2nd stage bootloader lives; a manifest part at this offset is the bootloader.
    uint32_t bootloaderOffset;
    UsbJtagWatchdog wdt;
    // RTC_CNTL_OPTION1 "force download boot" bit that must be cleared before a
    // reset or the chip comes back up in the bootloader (ESP32-S2/S3). 0 = none.
    uint32_t forceDownloadReg;
    uint32_t forceDownloadMask;
    // Supported by this flasher. (ESP8266's ROM protocol differs; ESP32-P4 needs
    // flash power-up steps that are not implemented yet.)
    bool supported;
    // eFuse word holding the low four bytes of the factory MAC address (the next word's low 16 bits are the
    // top two). 0 = not known here.
    uint32_t macReg;
};

// Returns nullptr for unknown ids.
const ChipInfo* chipInfo(ChipId id);
const ChipInfo* chipByMagic(uint32_t magic);
const ChipInfo* chipBySecurityId(uint32_t chipId);
// Case-insensitive match on manifest chipFamily strings.
const ChipInfo* chipByFamily(const char* family);
const char* chipName(ChipId id);

}  // namespace espflash
