#include "chips.h"

#include <cctype>

namespace espflash {

namespace {

constexpr uint16_t NO_ID = 0xFFFF;

// clang-format off
constexpr UsbJtagWatchdog NO_WDT = {0, 0, 0, 0, 0, 0};
// ESP32-S3: RTCCNTL base 0x60008000
constexpr UsbJtagWatchdog S3_WDT = {0x60008098, 0x600080B0, 0x600080B4, 0x600080B8, 1u << 31, 0x8F1D312A};
// ESP32-C3: RTCCNTL base 0x60008000
constexpr UsbJtagWatchdog C3_WDT = {0x60008090, 0x600080A8, 0x600080AC, 0x600080B0, 1u << 31, 0x8F1D312A};
// ESP32-C6 / C5 / C61: LP_WDT base 0x600B1C00
constexpr UsbJtagWatchdog C6_WDT = {0x600B1C00, 0x600B1C18, 0x600B1C1C, 0x600B1C20, 1u << 18, RTC_WDT_KEY};
// ESP32-H2: LP_WDT base 0x600B1C00, different offsets
constexpr UsbJtagWatchdog H2_WDT = {0x600B1C00, 0x600B1C1C, 0x600B1C20, 0x600B1C24, 1u << 18, RTC_WDT_KEY};

const ChipInfo kChips[] = {
    // id               family       magic       secId  imgId  encFl  md5    btldr   usbjtag  forceDlReg  mask  supported  macReg
    {ChipId::Esp8266,  "ESP8266",   0xFFF0C101, NO_ID, NO_ID, false, false, 0x0,    NO_WDT, 0,          0,   false, 0},
    {ChipId::Esp32,    "ESP32",     0x00F01D83, NO_ID, 0,     false, true,  0x1000, NO_WDT, 0,          0,   true, 0x3FF5A004},
    {ChipId::Esp32S2,  "ESP32-S2",  0x000007C6, NO_ID, 2,     true,  true,  0x1000, NO_WDT, 0x3F408128, 0x1, true, 0x3F41A044},
    {ChipId::Esp32S3,  "ESP32-S3",  0,          9,     9,     true,  true,  0x0,    S3_WDT, 0x6000812C, 0x1, true, 0x60007044},
    {ChipId::Esp32C2,  "ESP32-C2",  0,          12,    12,    true,  true,  0x0,    NO_WDT, 0,          0,   true, 0x60008840},
    {ChipId::Esp32C3,  "ESP32-C3",  0,          5,     5,     true,  true,  0x0,    C3_WDT, 0,          0,   true, 0x60008844},
    {ChipId::Esp32C5,  "ESP32-C5",  0,          23,    23,    true,  true,  0x2000, C6_WDT, 0,          0,   true, 0},
    {ChipId::Esp32C6,  "ESP32-C6",  0,          13,    13,    true,  true,  0x0,    C6_WDT, 0,          0,   true, 0x600B0844},
    {ChipId::Esp32C61, "ESP32-C61", 0,          20,    20,    true,  true,  0x0,    C6_WDT, 0,          0,   true, 0},
    {ChipId::Esp32H2,  "ESP32-H2",  0,          16,    16,    true,  true,  0x0,    H2_WDT, 0,          0,   true, 0x600B0844},
    {ChipId::Esp32P4,  "ESP32-P4",  0,          18,    18,    true,  true,  0x2000, NO_WDT, 0x50110008, 0x4, false, 0},
};
// clang-format on

bool ieq(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b) {
        if (std::toupper(static_cast<unsigned char>(*a)) != std::toupper(static_cast<unsigned char>(*b)))
            return false;
    }
    return *a == *b;
}

}  // namespace

const ChipInfo* chipInfo(ChipId id) {
    for (const auto& c : kChips)
        if (c.id == id) return &c;
    return nullptr;
}

const ChipInfo* chipByMagic(uint32_t magic) {
    if (magic == 0) return nullptr;
    for (const auto& c : kChips)
        if (c.magic == magic) return &c;
    return nullptr;
}

const ChipInfo* chipBySecurityId(uint32_t id) {
    for (const auto& c : kChips)
        if (c.securityChipId != NO_ID && c.securityChipId == id) return &c;
    return nullptr;
}

const ChipInfo* chipByFamily(const char* family) {
    if (!family) return nullptr;
    for (const auto& c : kChips)
        if (ieq(c.family, family)) return &c;
    return nullptr;
}

const char* chipName(ChipId id) {
    const ChipInfo* c = chipInfo(id);
    return c ? c->family : "unknown";
}

}  // namespace espflash
