#include "rom_loader.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace espflash {

namespace {

constexpr uint8_t DIR_REQUEST = 0x00;
constexpr uint8_t DIR_RESPONSE = 0x01;
constexpr uint8_t ROM_INVALID_RECV_MSG = 0x05;

// ROM error codes (esptool's FatalError.WithResult table).
const char* romErrorText(uint8_t code) {
    switch (code) {
        case 0x05: return "received message is invalid";
        case 0x06: return "failed to act on received message";
        case 0x07: return "invalid CRC in message";
        case 0x08: return "flash write error";
        case 0x09: return "flash read error";
        case 0x0A: return "flash read length error";
        case 0x0B: return "deflate error";
        default: return "unknown error";
    }
}

// ESP32 (classic) ROM baud rate workaround registers, from esptool targets/esp32.py.
constexpr uint32_t ESP32_RTCCALICFG1 = 0x3FF5F06C;
constexpr uint32_t ESP32_EFUSE_RD_REG_BASE = 0x3FF5A000;

}  // namespace

uint32_t timeoutPerMb(uint32_t msPerMb, uint32_t sizeBytes) {
    uint64_t t = uint64_t(msPerMb) * sizeBytes / 1000000ULL;
    return t < DEFAULT_TIMEOUT_MS ? DEFAULT_TIMEOUT_MS : uint32_t(t);
}

uint8_t RomLoader::checksum(const uint8_t* data, size_t len, uint8_t state) {
    for (size_t i = 0; i < len; ++i) state ^= data[i];
    return state;
}

bool RomLoader::fail(const std::string& msg) {
    error_ = msg;
    trace("error: %s", msg.c_str());
    return false;
}

void RomLoader::trace(const char* fmt, ...) {
    if (!trace_) return;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    trace_(buf, traceCtx_);
}

// ---------------------------------------------------------------- transport

bool RomLoader::sendPacket(Op op, const uint8_t* data, size_t len, uint32_t chk) {
    std::vector<uint8_t> raw;
    raw.reserve(8 + len);
    raw.push_back(DIR_REQUEST);
    raw.push_back(uint8_t(op));
    raw.push_back(uint8_t(len));
    raw.push_back(uint8_t(len >> 8));
    putLe32(raw, chk);
    raw.insert(raw.end(), data, data + len);
    tx_.clear();
    slipEncode(raw.data(), raw.size(), tx_);
    return port_.write(tx_.data(), tx_.size());
}

bool RomLoader::readPacket(std::vector<uint8_t>& out, uint32_t timeoutMs, bool& portGone) {
    portGone = false;
    uint32_t start = clock_.millis();
    for (;;) {
        while (rxPos_ < rxLen_) {
            if (decoder_.push(rx_[rxPos_++])) {
                out = decoder_.packet();
                return true;
            }
        }
        uint32_t elapsed = clock_.millis() - start;
        if (elapsed >= timeoutMs) return false;
        int n = port_.read(rx_, sizeof(rx_), timeoutMs - elapsed);
        if (n < 0) {
            portGone = true;
            return false;
        }
        rxPos_ = 0;
        rxLen_ = size_t(n);
    }
}

void RomLoader::drain(uint32_t ms) {
    clock_.delayMs(ms);
    port_.flushInput();
    rxPos_ = rxLen_ = 0;
    decoder_.reset();
}

RomLoader::CmdResult RomLoader::command(Op op, const uint8_t* data, size_t len, uint32_t chk,
                                        uint32_t timeoutMs, Response& resp) {
    if (!sendPacket(op, data, len, chk)) return CmdResult::PortGone;

    // Like esptool: skip unrelated responses (extra SYNC replies etc.) until
    // one for this opcode arrives.
    std::vector<uint8_t> pkt;
    for (int i = 0; i < 100; ++i) {
        bool gone = false;
        if (!readPacket(pkt, timeoutMs, gone)) return gone ? CmdResult::PortGone : CmdResult::Timeout;
        if (pkt.size() < 8 || pkt[0] != DIR_RESPONSE) continue;
        uint8_t opRet = pkt[1];
        resp.value = getLe32(&pkt[4]);
        resp.data.assign(pkt.begin() + 8, pkt.end());
        if (opRet == uint8_t(op)) return CmdResult::Ok;
        if (resp.data.size() >= 2 && resp.data[0] != 0 && resp.data[1] == ROM_INVALID_RECV_MSG) {
            // The ROM repeats "invalid message" several times; swallow them.
            drain(200);
            return CmdResult::Unsupported;
        }
    }
    return CmdResult::Mismatch;
}

bool RomLoader::checkCommand(const char* what, Op op, const uint8_t* data, size_t len, uint32_t chk,
                             uint32_t timeoutMs, size_t respLen, Response* respOut) {
    Response r;
    switch (command(op, data, len, chk, timeoutMs, r)) {
        case CmdResult::Ok: break;
        case CmdResult::Timeout: return fail(std::string(what) + ": timed out waiting for response");
        case CmdResult::PortGone: return fail(std::string(what) + ": serial port disconnected");
        case CmdResult::Unsupported: return fail(std::string(what) + ": command not supported by target");
        case CmdResult::Mismatch: return fail(std::string(what) + ": response doesn't match request");
    }
    // Status bytes follow the expected response payload. The ROM sends 4
    // (status, error, 0, 0); only the first two matter.
    if (r.data.size() < respLen + 2) {
        if (r.data.size() >= 2 && r.data[0] != 0) {
            char buf[96];
            snprintf(buf, sizeof(buf), "%s: failed (0x%02x %s)", what, r.data[1], romErrorText(r.data[1]));
            return fail(buf);
        }
        return fail(std::string(what) + ": short status response");
    }
    if (r.data[respLen] != 0) {
        uint8_t code = r.data[respLen + 1];
        char buf[96];
        snprintf(buf, sizeof(buf), "%s: failed (0x%02x %s)", what, code, romErrorText(code));
        return fail(buf);
    }
    if (respOut) *respOut = std::move(r);
    return true;
}

// ---------------------------------------------------------------- connect

bool RomLoader::resetToBootloader(int attempt) {
    switch (port_.resetStyle()) {
        case ResetStyle::Classic: {
            // esptool's UnixTightReset: both lines change in one request.
            // dtr asserted -> IO0 low, rts asserted -> EN low.
            // Alternate a short and a long boot delay like esptool does, for
            // boards with slow EN capacitors.
            uint32_t delay = (attempt % 2 == 0) ? 50 : 550;
            port_.setDtrRts(false, false);
            port_.setDtrRts(true, true);
            port_.setDtrRts(false, true);  // IO0 high, EN low: in reset
            clock_.delayMs(100);
            port_.setDtrRts(true, false);  // IO0 low, EN high: boots into ROM loader
            clock_.delayMs(delay);
            port_.setDtrRts(false, false);  // release IO0
            return true;
        }
        case ResetStyle::UsbJtagSerial:
            // esptool's USBJTAGSerialReset, collapsed to the distinct line states.
            port_.setDtrRts(false, false);
            clock_.delayMs(100);
            port_.setDtrRts(true, false);
            clock_.delayMs(100);
            port_.setDtrRts(true, true);
            port_.setDtrRts(false, true);
            clock_.delayMs(100);
            port_.setDtrRts(false, false);
            return true;
        case ResetStyle::None:
            return false;
    }
    return false;
}

bool RomLoader::sync() {
    uint8_t payload[36] = {0x07, 0x07, 0x12, 0x20};
    memset(payload + 4, 0x55, 32);
    Response r;
    CmdResult res = command(Op::SYNC, payload, sizeof(payload), 0, SYNC_TIMEOUT_MS, r);
    if (res == CmdResult::PortGone) return fail("serial port disconnected during sync");
    if (res != CmdResult::Ok) return false;
    // The ROM answers SYNC 8 times; consume the rest so they don't confuse
    // the next command.
    std::vector<uint8_t> pkt;
    for (int i = 0; i < 7; ++i) {
        bool gone = false;
        if (!readPacket(pkt, SYNC_TIMEOUT_MS, gone)) break;
    }
    return true;
}

bool RomLoader::connect(int attempts, bool reset) {
    chip_ = nullptr;
    error_.clear();
    port_.setBaud(ROM_BAUD);
    for (int attempt = 0; attempt < attempts; ++attempt) {
        port_.flushInput();
        bool didReset = reset && resetToBootloader(attempt);
        trace("connect attempt %d%s", attempt + 1, didReset ? " (reset)" : " (no reset lines)");
        for (int i = 0; i < 5; ++i) {
            port_.flushInput();
            rxPos_ = rxLen_ = 0;
            decoder_.reset();
            if (sync()) {
                trace("synced");
                return true;
            }
            if (error_.find("disconnected") != std::string::npos) return false;
            clock_.delayMs(50);
        }
    }
    return fail(port_.resetStyle() == ResetStyle::None
                    ? "no response from bootloader (hold BOOT/IO0 and reset the target, then retry)"
                    : "no response from bootloader (check cable; try holding BOOT while connecting)");
}

bool RomLoader::detectChip() {
    // Newer chips (S3 and later) report a chip id via GET_SECURITY_INFO:
    // 20 bytes payload = flags(4) crypt_cnt(1) key_purposes(7) chip_id(4) api_version(4).
    // ESP32-S2 returns 12 bytes (no chip id); ESP32/ESP8266 don't know the command.
    Response r;
    CmdResult res = command(Op::GET_SECURITY_INFO, nullptr, 0, 0, DEFAULT_TIMEOUT_MS, r);
    if (res == CmdResult::PortGone) return fail("serial port disconnected");
    if (res == CmdResult::Ok && r.data.size() >= 22 && r.data[20] == 0) {
        uint32_t id = getLe32(&r.data[12]);
        chip_ = chipBySecurityId(id);
        if (!chip_) {
            char buf[64];
            snprintf(buf, sizeof(buf), "unknown chip id %u", unsigned(id));
            return fail(buf);
        }
        trace("chip id %u -> %s", unsigned(id), chip_->family);
        return true;
    }
    if (res == CmdResult::Timeout) drain(100);

    uint32_t magic = 0;
    if (!readReg(CHIP_DETECT_MAGIC_REG, magic)) return false;
    chip_ = chipByMagic(magic);
    if (!chip_) {
        char buf[64];
        snprintf(buf, sizeof(buf), "unknown chip magic 0x%08x", unsigned(magic));
        return fail(buf);
    }
    trace("chip magic 0x%08x -> %s", unsigned(magic), chip_->family);
    return true;
}

bool RomLoader::prepareTarget() {
    if (!chip_) return fail("chip not detected");
    if (port_.resetStyle() != ResetStyle::UsbJtagSerial) return true;
    const UsbJtagWatchdog& w = chip_->wdt;
    if (w.wdtConfig0 == 0) return true;
    // Same as esptool's disable_watchdogs(): stop the RTC WDT and make the
    // super watchdog feed itself, otherwise the target resets mid-flash.
    trace("disabling RTC watchdogs (USB-Serial/JTAG)");
    if (!writeReg(w.wdtWprotect, RTC_WDT_KEY)) return false;
    if (!writeReg(w.wdtConfig0, 0)) return false;
    if (!writeReg(w.wdtWprotect, 0)) return false;
    if (w.swdConf) {
        uint32_t v = 0;
        if (!writeReg(w.swdWprotect, w.swdKey)) return false;
        if (!readReg(w.swdConf, v)) return false;
        if (!writeReg(w.swdConf, v | w.swdAutoFeedBit)) return false;
        if (!writeReg(w.swdWprotect, 0)) return false;
    }
    return true;
}

// ---------------------------------------------------------------- registers

bool RomLoader::readReg(uint32_t addr, uint32_t& value) {
    std::vector<uint8_t> d;
    putLe32(d, addr);
    Response r;
    if (!checkCommand("read register", Op::READ_REG, d.data(), d.size(), 0, DEFAULT_TIMEOUT_MS, 0, &r))
        return false;
    value = r.value;
    return true;
}

bool RomLoader::writeReg(uint32_t addr, uint32_t value, uint32_t mask, uint32_t delayUs) {
    std::vector<uint8_t> d;
    putLe32(d, addr);
    putLe32(d, value);
    putLe32(d, mask);
    putLe32(d, delayUs);
    return checkCommand("write register", Op::WRITE_REG, d.data(), d.size(), 0, DEFAULT_TIMEOUT_MS, 0);
}

bool RomLoader::readMac(uint8_t mac[6]) {
    if (!chip_ || !chip_->macReg) return false;
    uint32_t lo = 0, hi = 0;
    if (!readReg(chip_->macReg, lo) || !readReg(chip_->macReg + 4, hi)) return false;
    mac[0] = uint8_t(hi >> 8);
    mac[1] = uint8_t(hi);
    mac[2] = uint8_t(lo >> 24);
    mac[3] = uint8_t(lo >> 16);
    mac[4] = uint8_t(lo >> 8);
    mac[5] = uint8_t(lo);
    return true;
}

// ---------------------------------------------------------------- flash

bool RomLoader::spiAttach() {
    // hspi_arg = 0 (default flash pins) + ROM-only "is legacy" word.
    uint8_t d[8] = {0};
    return checkCommand("attach SPI flash", Op::SPI_ATTACH, d, sizeof(d), 0, DEFAULT_TIMEOUT_MS, 0);
}

bool RomLoader::setFlashParams(uint32_t flashSizeBytes) {
    std::vector<uint8_t> d;
    putLe32(d, 0);               // fl_id
    putLe32(d, flashSizeBytes);  // total size
    putLe32(d, 64 * 1024);       // block size
    putLe32(d, 4 * 1024);        // sector size
    putLe32(d, 256);             // page size
    putLe32(d, 0xFFFF);          // status mask
    return checkCommand("set SPI params", Op::SPI_SET_PARAMS, d.data(), d.size(), 0, DEFAULT_TIMEOUT_MS, 0);
}

bool RomLoader::changeBaud(uint32_t baud) {
    if (!chip_) return fail("chip not detected");
    if (chip_->id == ChipId::Esp32C2) {
        // C2 ROMs with a 26 MHz crystal need extra handling (see esptool); stay at 115200.
        trace("ESP32-C2: keeping 115200 baud");
        return true;
    }
    uint32_t romBaud = baud;
    if (chip_->id == ChipId::Esp32) {
        // esptool's ESP32ROM.change_baud(): the ROM derives the UART divider
        // from its own (possibly wrong) crystal estimate, so pre-scale.
        uint32_t cali = 0, efuse4 = 0;
        if (!readReg(ESP32_RTCCALICFG1, cali)) return false;
        if (!readReg(ESP32_EFUSE_RD_REG_BASE + 4 * 4, efuse4)) return false;
        uint64_t caliVal = (cali >> 7) & 0x01FFFFFF;
        uint64_t clk8m = efuse4 & 0xFF;
        uint64_t romFreq = caliVal * 15625ULL * clk8m / 40ULL;
        uint64_t validFreq = romFreq > 33000000ULL ? 40000000ULL : 26000000ULL;
        if (romFreq != 0) romBaud = uint32_t(uint64_t(baud) * romFreq / validFreq);
        trace("ESP32 ROM crystal estimate %u Hz, sending baud %u", unsigned(romFreq), unsigned(romBaud));
    }
    std::vector<uint8_t> d;
    putLe32(d, romBaud);
    putLe32(d, 0);  // ROM: second argument (old baud) must be 0
    Response r;
    CmdResult res = command(Op::CHANGE_BAUDRATE, d.data(), d.size(), 0, DEFAULT_TIMEOUT_MS, r);
    if (res != CmdResult::Ok) return fail("change baud rate: no response");
    if (!port_.setBaud(baud)) return fail("could not change local baud rate");
    drain(50);  // discard garbage sent during the switch
    return true;
}

bool RomLoader::flashBegin(uint32_t size, uint32_t offset) {
    if (!chip_) return fail("chip not detected");
    uint32_t numBlocks = (size + FLASH_WRITE_SIZE - 1) / FLASH_WRITE_SIZE;
    std::vector<uint8_t> d;
    putLe32(d, size);  // erase size
    putLe32(d, numBlocks);
    putLe32(d, FLASH_WRITE_SIZE);
    putLe32(d, offset);
    if (chip_->romFlashBeginHasEncryptFlag) putLe32(d, 0);  // not encrypted
    // The ROM erases the whole region before answering.
    uint32_t timeout = timeoutPerMb(ERASE_MS_PER_MB, size);
    trace("flash begin offset 0x%x size %u (%u blocks)", unsigned(offset), unsigned(size), unsigned(numBlocks));
    return checkCommand("erase/begin flash", Op::FLASH_BEGIN, d.data(), d.size(), 0, timeout, 0);
}

bool RomLoader::flashBlock(const uint8_t* data, size_t len, uint32_t seq) {
    if (len > FLASH_WRITE_SIZE) return fail("block too large");
    std::vector<uint8_t> d;
    d.reserve(16 + FLASH_WRITE_SIZE);
    putLe32(d, FLASH_WRITE_SIZE);
    putLe32(d, seq);
    putLe32(d, 0);
    putLe32(d, 0);
    d.insert(d.end(), data, data + len);
    d.resize(16 + FLASH_WRITE_SIZE, 0xFF);  // pad the last block like esptool
    uint8_t chk = checksum(d.data() + 16, FLASH_WRITE_SIZE);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (checkCommand("write flash block", Op::FLASH_DATA, d.data(), d.size(), chk, DEFAULT_TIMEOUT_MS, 0))
            return true;
        if (error_.find("disconnected") != std::string::npos) return false;
        trace("block %u failed, retrying", unsigned(seq));
    }
    return false;
}

bool RomLoader::flashEnd(bool reboot) {
    std::vector<uint8_t> d;
    putLe32(d, reboot ? 0 : 1);
    return checkCommand("leave flash mode", Op::FLASH_END, d.data(), d.size(), 0, DEFAULT_TIMEOUT_MS, 0);
}

bool RomLoader::flashMd5(uint32_t addr, uint32_t size, std::string& hexOut) {
    std::vector<uint8_t> d;
    putLe32(d, addr);
    putLe32(d, size);
    putLe32(d, 0);
    putLe32(d, 0);
    Response r;
    if (!checkCommand("calculate MD5", Op::SPI_FLASH_MD5, d.data(), d.size(), 0, timeoutPerMb(MD5_MS_PER_MB, size), 32,
                      &r))
        return false;
    // The ROM replies with the digest already hex-encoded (32 ASCII chars).
    hexOut.assign(reinterpret_cast<const char*>(r.data.data()), 32);
    for (auto& c : hexOut)
        if (c >= 'A' && c <= 'F') c = char(c - 'A' + 'a');
    return true;
}

void RomLoader::hardReset() {
    if (chip_ && chip_->forceDownloadReg) {
        // esptool: clear "force download boot" or the chip comes back in the loader.
        writeReg(chip_->forceDownloadReg, 0, chip_->forceDownloadMask);
    }
    switch (port_.resetStyle()) {
        case ResetStyle::Classic:
            port_.setDtrRts(false, true);  // EN low
            clock_.delayMs(100);
            port_.setDtrRts(false, false);
            break;
        case ResetStyle::UsbJtagSerial:
            port_.setDtrRts(false, true);
            clock_.delayMs(200);
            port_.setDtrRts(false, false);
            clock_.delayMs(200);
            break;
        case ResetStyle::None: {
            // No reset line: ask the ROM to run the freshly written app.
            // (esptool's soft_reset: flash_begin(0, 0) + flash_finish(False).)
            if (flashBegin(0, 0)) {
                std::vector<uint8_t> d;
                putLe32(d, 1);
                sendPacket(Op::FLASH_END, d.data(), d.size(), 0);
            }
            break;
        }
    }
}

}  // namespace espflash
