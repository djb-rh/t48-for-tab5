// Client for the Espressif ROM serial bootloader ("download mode").
//
// Talks the same protocol as esptool with --no-stub: SLIP-framed command
// packets, plain (uncompressed) FLASH_DATA writes and SPI_FLASH_MD5 for
// verification. The constants and command layouts mirror esptool's
// loader.py; see docs/protocol-notes.md for the cross-references.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "chips.h"
#include "serial_port.h"
#include "slip.h"

namespace espflash {

enum class Op : uint8_t {
    FLASH_BEGIN = 0x02,
    FLASH_DATA = 0x03,
    FLASH_END = 0x04,
    MEM_BEGIN = 0x05,
    MEM_END = 0x06,
    MEM_DATA = 0x07,
    SYNC = 0x08,
    WRITE_REG = 0x09,
    READ_REG = 0x0A,
    SPI_SET_PARAMS = 0x0B,
    SPI_ATTACH = 0x0D,
    CHANGE_BAUDRATE = 0x0F,
    SPI_FLASH_MD5 = 0x13,
    GET_SECURITY_INFO = 0x14,
};

constexpr uint32_t ROM_BAUD = 115200;
constexpr uint32_t FLASH_WRITE_SIZE = 0x400;  // ROM block size used by esptool
constexpr uint32_t FLASH_SECTOR_SIZE = 0x1000;
constexpr uint32_t CHIP_DETECT_MAGIC_REG = 0x40001000;

// Timeouts (ms), same values as esptool's defaults.
constexpr uint32_t DEFAULT_TIMEOUT_MS = 3000;
constexpr uint32_t SYNC_TIMEOUT_MS = 100;
constexpr uint32_t ERASE_MS_PER_MB = 40000;  // ROM erases the whole region in FLASH_BEGIN
constexpr uint32_t MD5_MS_PER_MB = 8000;

uint32_t timeoutPerMb(uint32_t msPerMb, uint32_t sizeBytes);

class RomLoader {
public:
    RomLoader(SerialPort& port, Clock& clock) : port_(port), clock_(clock) {}

    // Resets the target into download mode (according to the port's reset
    // style) and SYNCs. Tries `attempts` reset cycles. reset = false only
    // SYNCs: for a target that is in download mode already (one that left the
    // bus when it was reset and has come back).
    bool connect(int attempts = 7, bool reset = true);

    // Identifies the chip. Must follow connect().
    bool detectChip();
    const ChipInfo* chip() const { return chip_; }

    // Post-connect fixups esptool does for USB-Serial/JTAG targets.
    bool prepareTarget();

    bool spiAttach();
    bool setFlashParams(uint32_t flashSizeBytes);

    // Switches both ends to `baud`. Only call when port.baudMatters().
    bool changeBaud(uint32_t baud);

    // Erases `size` bytes at `offset` and opens a write session.
    bool flashBegin(uint32_t size, uint32_t offset);
    // Writes one block (<= FLASH_WRITE_SIZE bytes, padded with 0xFF).
    bool flashBlock(const uint8_t* data, size_t len, uint32_t seq);
    // Leaves flash mode. reboot=true asks the ROM to run the app.
    bool flashEnd(bool reboot);
    // 32 lowercase hex chars on success.
    bool flashMd5(uint32_t addr, uint32_t size, std::string& hexOut);

    bool readReg(uint32_t addr, uint32_t& value);
    bool writeReg(uint32_t addr, uint32_t value, uint32_t mask = 0xFFFFFFFF, uint32_t delayUs = 0);

    // The factory MAC address from eFuse, most significant byte first. False where the chip's eFuse layout is
    // not known here.
    bool readMac(uint8_t mac[6]);

    // Resets the target out of the bootloader into its application.
    void hardReset();

    const std::string& lastError() const { return error_; }
    // Raw protocol log hook (optional). Called with short human-readable lines.
    void setTrace(void (*fn)(const char*, void*), void* ctx) {
        trace_ = fn;
        traceCtx_ = ctx;
    }

    // Exposed for tests.
    static uint8_t checksum(const uint8_t* data, size_t len, uint8_t state = 0xEF);

private:
    struct Response {
        uint32_t value = 0;
        std::vector<uint8_t> data;
    };

    enum class CmdResult { Ok, Timeout, PortGone, Unsupported, Mismatch };

    bool resetToBootloader(int attempt);
    bool sync();
    bool sendPacket(Op op, const uint8_t* data, size_t len, uint32_t chk);
    // Reads one SLIP packet. Returns false on timeout / port loss.
    bool readPacket(std::vector<uint8_t>& out, uint32_t timeoutMs, bool& portGone);
    CmdResult command(Op op, const uint8_t* data, size_t len, uint32_t chk, uint32_t timeoutMs,
                      Response& resp);
    // command() + status-byte check. `respLen` is the number of payload bytes
    // that precede the status bytes.
    bool checkCommand(const char* what, Op op, const uint8_t* data, size_t len, uint32_t chk,
                      uint32_t timeoutMs, size_t respLen, Response* respOut = nullptr);
    void drain(uint32_t ms);
    bool fail(const std::string& msg);
    void trace(const char* fmt, ...);

    SerialPort& port_;
    Clock& clock_;
    SlipDecoder decoder_{4200};
    uint8_t rx_[256];
    size_t rxPos_ = 0, rxLen_ = 0;
    std::vector<uint8_t> tx_;
    const ChipInfo* chip_ = nullptr;
    std::string error_;
    void (*trace_)(const char*, void*) = nullptr;
    void* traceCtx_ = nullptr;
};

// Little-endian helpers.
inline void putLe32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(uint8_t(x));
    v.push_back(uint8_t(x >> 8));
    v.push_back(uint8_t(x >> 16));
    v.push_back(uint8_t(x >> 24));
}
inline uint32_t getLe32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

}  // namespace espflash
