#include "usb_bridge.h"

#include <cstring>

namespace espflash {

namespace {

constexpr uint8_t DESC_CONFIG = 2;
constexpr uint8_t DESC_INTERFACE = 4;
constexpr uint8_t DESC_ENDPOINT = 5;

constexpr uint8_t CLASS_CDC = 0x02;
constexpr uint8_t SUBCLASS_ACM = 0x02;
constexpr uint8_t CLASS_CDC_DATA = 0x0A;

constexpr uint8_t EP_BULK = 2;
constexpr uint8_t EP_INTERRUPT = 3;

// bmRequestType values
constexpr uint8_t CLASS_IFACE_OUT = 0x21;
constexpr uint8_t VENDOR_IFACE_OUT = 0x41;  // CP210x
constexpr uint8_t VENDOR_DEV_OUT = 0x40;    // CH34x, FTDI
constexpr uint8_t VENDOR_DEV_IN = 0xC0;

// CDC
constexpr uint8_t CDC_SET_LINE_CODING = 0x20;
constexpr uint8_t CDC_SET_CONTROL_LINE_STATE = 0x22;

// CP210x (AN571)
constexpr uint8_t CP_IFC_ENABLE = 0x00;
constexpr uint8_t CP_SET_LINE_CTL = 0x03;
constexpr uint8_t CP_SET_MHS = 0x07;
constexpr uint8_t CP_SET_BAUDRATE = 0x1E;
constexpr uint16_t CP_UART_ENABLE = 0x0001;
constexpr uint16_t CP_LINE_8N1 = 0x0800;  // 8 data bits << 8 | parity none | 1 stop

// CH34x (Linux ch341.c)
constexpr uint8_t CH_REQ_READ_VERSION = 0x5F;
constexpr uint8_t CH_REQ_WRITE_REG = 0x9A;
constexpr uint8_t CH_REQ_SERIAL_INIT = 0xA1;
constexpr uint8_t CH_REQ_MODEM_CTRL = 0xA4;
constexpr uint16_t CH_REG_DIVISOR_PRESCALER = 0x1312;
constexpr uint16_t CH_REG_LCR2_LCR = 0x2518;
constexpr uint8_t CH_LCR_8N1 = 0xC3;  // ENABLE_RX | ENABLE_TX | CS8
constexpr uint8_t CH_BIT_DTR = 1 << 5;
constexpr uint8_t CH_BIT_RTS = 1 << 6;
constexpr uint32_t CH_CLKRATE = 48000000;

// FTDI (ftdi_sio.h)
constexpr uint8_t FT_RESET = 0x00;
constexpr uint8_t FT_SET_MODEM_CTRL = 0x01;
constexpr uint8_t FT_SET_FLOW_CTRL = 0x02;
constexpr uint8_t FT_SET_BAUDRATE = 0x03;
constexpr uint8_t FT_SET_DATA = 0x04;
constexpr uint8_t FT_SET_LATENCY = 0x09;

ControlRequest req(uint8_t type, uint8_t r, uint16_t value, uint16_t index, const uint8_t* data = nullptr,
                   uint16_t len = 0) {
    ControlRequest c{};
    c.bmRequestType = type;
    c.bRequest = r;
    c.wValue = value;
    c.wIndex = index;
    c.wLength = len;
    if (data && len) memcpy(c.data, data, len <= 8 ? len : 8);
    return c;
}

uint32_t ch341ClkDiv(int ps, int fact) { return 1u << (12 - 3 * ps - fact); }

}  // namespace

const char* bridgeName(BridgeKind k) {
    switch (k) {
        case BridgeKind::CdcAcm: return "CDC-ACM";
        case BridgeKind::Cp210x: return "CP210x";
        case BridgeKind::Ch34x: return "CH34x";
        case BridgeKind::Ftdi: return "FTDI";
        default: return "unknown";
    }
}

bool parseSerialLayout(const UsbDeviceInfo& dev, const uint8_t* cfg, size_t len, SerialLayout& out) {
    out = SerialLayout();
    struct Iface {
        uint8_t num, alt, cls, sub;
        uint8_t bulkIn, bulkOut, intIn;
        uint16_t inMax, outMax;
    };
    std::vector<Iface> ifs;
    Iface* cur = nullptr;
    for (size_t i = 0; i + 2 <= len;) {
        uint8_t dl = cfg[i], dt = cfg[i + 1];
        if (dl < 2 || i + dl > len) break;
        const uint8_t* d = cfg + i;
        if (dt == DESC_CONFIG && dl >= 9) {
            out.configValue = d[5];
            out.numInterfaces = d[4];
        } else if (dt == DESC_INTERFACE && dl >= 9) {
            ifs.push_back(Iface{d[2], d[3], d[5], d[6], 0, 0, 0, 64, 64});
            cur = &ifs.back();
        } else if (dt == DESC_ENDPOINT && dl >= 7 && cur) {
            uint8_t addr = d[2], type = d[3] & 0x03;
            uint16_t mps = uint16_t(d[4] | (d[5] << 8)) & 0x7FF;
            if (type == EP_BULK) {
                if (addr & 0x80) {
                    if (!cur->bulkIn) { cur->bulkIn = addr; cur->inMax = mps; }
                } else if (!cur->bulkOut) {
                    cur->bulkOut = addr;
                    cur->outMax = mps;
                }
            } else if (type == EP_INTERRUPT && (addr & 0x80) && !cur->intIn) {
                cur->intIn = addr;
            }
        }
        i += dl;
    }

    // 1) Standard CDC-ACM: a communication interface + a data interface.
    for (const auto& c : ifs) {
        if (c.cls != CLASS_CDC || c.sub != SUBCLASS_ACM || c.alt != 0) continue;
        for (const auto& d : ifs) {
            if (d.cls == CLASS_CDC_DATA && d.bulkIn && d.bulkOut) {
                out.kind = BridgeKind::CdcAcm;
                out.ctrlIface = c.num;
                out.dataIface = d.num;
                out.intIn = c.intIn;
                out.bulkIn = d.bulkIn;
                out.bulkOut = d.bulkOut;
                out.bulkInMax = d.inMax;
                out.bulkOutMax = d.outMax;
                return true;
            }
        }
    }

    // 2) Vendor-specific bridges, recognised by VID.
    BridgeKind kind = BridgeKind::Unknown;
    if (dev.vid == VID_SILABS) kind = BridgeKind::Cp210x;
    else if (dev.vid == VID_WCH) kind = BridgeKind::Ch34x;
    else if (dev.vid == VID_FTDI) kind = BridgeKind::Ftdi;
    if (kind == BridgeKind::Unknown) return false;

    // Interfaces with a bulk pair. Multi-port FTDI parts (FT2232H on the
    // ESP-Prog) use port A for JTAG and the *last* port for the UART, so
    // prefer the last candidate there; everyone else gets the first.
    const Iface* pick = nullptr;
    int candidates = 0;
    for (const auto& c : ifs) {
        if (c.alt != 0 || !c.bulkIn || !c.bulkOut) continue;
        ++candidates;
        if (!pick || kind == BridgeKind::Ftdi) pick = &c;
    }
    if (!pick) return false;
    out.kind = kind;
    out.ctrlIface = out.dataIface = pick->num;
    out.bulkIn = pick->bulkIn;
    out.bulkOut = pick->bulkOut;
    out.bulkInMax = pick->inMax;
    out.bulkOutMax = pick->outMax;
    if (kind == BridgeKind::Ftdi) {
        out.ftdiIndex = candidates > 1 ? uint16_t(pick->num + 1) : 0;
        // bcdDevice identifies the FTDI family: 0x0700 FT2232H, 0x0800 FT4232H, 0x0900 FT232H.
        uint16_t fam = dev.bcdDevice & 0xFF00;
        out.ftdiHighSpeedChip = fam == 0x0700 || fam == 0x0800 || fam == 0x0900;
    }
    return true;
}

ResetStyle resetStyleFor(const UsbDeviceInfo& dev, const SerialLayout& layout) {
    if (dev.vid == VID_ESPRESSIF && dev.pid == PID_USB_JTAG_SERIAL) return ResetStyle::UsbJtagSerial;
    // Everything else (UART bridges, and Espressif USB-OTG CDC whose firmware
    // emulates the auto-reset circuit) gets the classic DTR/RTS dance.
    (void)layout;
    return ResetStyle::Classic;
}

// ---------------------------------------------------------------- CH34x

uint16_t ch341BaudValue(uint32_t speed, bool& ok) {
    // Port of ch341_get_divisor() from Linux drivers/usb/serial/ch341.c.
    ok = false;
    const uint32_t minBps = CH_CLKRATE / (ch341ClkDiv(0, 1) * 512);
    const uint32_t maxBps = CH_CLKRATE / (ch341ClkDiv(3, 0) * 2);
    if (speed < minBps) speed = minBps;
    if (speed > maxBps) speed = maxBps;

    uint32_t fact = 1;
    int ps;
    for (ps = 3; ps >= 0; --ps) {
        if (speed > CH_CLKRATE / (ch341ClkDiv(ps, 1) * 512)) break;
    }
    if (ps < 0) return 0;
    uint32_t clkDiv = ch341ClkDiv(ps, int(fact));
    uint32_t div = CH_CLKRATE / (clkDiv * speed);
    if (div < 9 || div > 255) {
        div /= 2;
        clkDiv *= 2;
        fact = 0;
    }
    if (div < 2) return 0;
    if (16 * CH_CLKRATE / (clkDiv * div) - 16 * speed >= 16 * speed - 16 * CH_CLKRATE / (clkDiv * (div + 1))) div++;
    if (fact == 1 && div % 2 == 0) {
        div /= 2;
        fact = 0;
    }
    ok = true;
    return uint16_t(((0x100 - div) << 8) | (fact << 2) | uint32_t(ps));
}

// ---------------------------------------------------------------- FTDI

uint32_t ftdiDivisor(uint32_t baud, bool highSpeedChip) {
    // ftdi_232bm_baud_base_to_divisor() / ftdi_2232h_baud_base_to_divisor().
    static const uint8_t divfrac[8] = {0, 3, 2, 4, 1, 5, 6, 7};
    uint32_t divisor3, divisor;
    if (highSpeedChip && baud >= 1200) {
        const uint64_t base = 120000000;
        divisor3 = uint32_t((8 * base + 5 * baud) / (10 * uint64_t(baud)));  // DIV_ROUND_CLOSEST(8*base, 10*baud)
    } else {
        const uint32_t base = 48000000;
        divisor3 = (base + baud) / (2 * baud);  // DIV_ROUND_CLOSEST(base, 2*baud)
    }
    divisor = divisor3 >> 3;
    divisor |= uint32_t(divfrac[divisor3 & 7]) << 14;
    if (divisor == 1) divisor = 0;
    else if (divisor == 0x4001) divisor = 1;
    if (highSpeedChip && baud >= 1200) divisor |= 0x00020000;  // disable the /2.5 prescaler
    return divisor;
}

size_t ftdiStripStatus(uint8_t* buf, size_t len, size_t maxPacket) {
    if (maxPacket < 3) return 0;
    size_t out = 0;
    for (size_t pos = 0; pos < len; pos += maxPacket) {
        size_t pkt = len - pos < maxPacket ? len - pos : maxPacket;
        if (pkt <= 2) continue;
        memmove(buf + out, buf + pos + 2, pkt - 2);
        out += pkt - 2;
    }
    return out;
}

// ---------------------------------------------------------------- requests

std::vector<ControlRequest> bridgeInitRequests(const SerialLayout& l) {
    std::vector<ControlRequest> r;
    switch (l.kind) {
        case BridgeKind::Cp210x:
            r.push_back(req(VENDOR_IFACE_OUT, CP_IFC_ENABLE, CP_UART_ENABLE, l.ctrlIface));
            r.push_back(req(VENDOR_IFACE_OUT, CP_SET_LINE_CTL, CP_LINE_8N1, l.ctrlIface));
            break;
        case BridgeKind::Ch34x:
            r.push_back(req(VENDOR_DEV_IN, CH_REQ_READ_VERSION, 0, 0, nullptr, 2));
            r.push_back(req(VENDOR_DEV_OUT, CH_REQ_SERIAL_INIT, 0, 0));
            break;
        case BridgeKind::Ftdi:
            r.push_back(req(VENDOR_DEV_OUT, FT_RESET, 0, l.ftdiIndex));
            r.push_back(req(VENDOR_DEV_OUT, FT_SET_FLOW_CTRL, 0, l.ftdiIndex));
            r.push_back(req(VENDOR_DEV_OUT, FT_SET_DATA, 8, l.ftdiIndex));  // 8N1
            r.push_back(req(VENDOR_DEV_OUT, FT_SET_LATENCY, 2, l.ftdiIndex));  // ms; default 16 slows replies
            break;
        default: break;
    }
    return r;
}

std::vector<ControlRequest> bridgeBaudRequests(const SerialLayout& l, uint32_t baud) {
    std::vector<ControlRequest> r;
    switch (l.kind) {
        case BridgeKind::CdcAcm: {
            uint8_t lc[7] = {uint8_t(baud), uint8_t(baud >> 8), uint8_t(baud >> 16), uint8_t(baud >> 24),
                             0 /*1 stop*/, 0 /*no parity*/, 8};
            r.push_back(req(CLASS_IFACE_OUT, CDC_SET_LINE_CODING, 0, l.ctrlIface, lc, 7));
            break;
        }
        case BridgeKind::Cp210x: {
            uint8_t b[4] = {uint8_t(baud), uint8_t(baud >> 8), uint8_t(baud >> 16), uint8_t(baud >> 24)};
            r.push_back(req(VENDOR_IFACE_OUT, CP_SET_BAUDRATE, 0, l.ctrlIface, b, 4));
            break;
        }
        case BridgeKind::Ch34x: {
            bool ok = false;
            uint16_t v = ch341BaudValue(baud, ok);
            if (!ok) return {};
            // Bit 7: don't hold data back until a full 32-byte packet arrives.
            // Linux only sets it for version > 0x27 (one 0x27 part has it inverted).
            if (l.ch34xVersion > 0x27) v |= 0x80;
            r.push_back(req(VENDOR_DEV_OUT, CH_REQ_WRITE_REG, CH_REG_DIVISOR_PRESCALER, v));
            // Chips before 0x30 have separate line-control registers that default to 8N1.
            if (l.ch34xVersion >= 0x30)
                r.push_back(req(VENDOR_DEV_OUT, CH_REQ_WRITE_REG, CH_REG_LCR2_LCR, CH_LCR_8N1));
            break;
        }
        case BridgeKind::Ftdi: {
            uint32_t d = ftdiDivisor(baud, l.ftdiHighSpeedChip);
            uint16_t value = uint16_t(d);
            uint16_t index = uint16_t(d >> 16);
            if (l.ftdiIndex) index = uint16_t((index << 8) | l.ftdiIndex);
            r.push_back(req(VENDOR_DEV_OUT, FT_SET_BAUDRATE, value, index));
            break;
        }
        default: break;
    }
    return r;
}

std::vector<ControlRequest> bridgeLineRequests(const SerialLayout& l, bool dtr, bool rts) {
    std::vector<ControlRequest> r;
    switch (l.kind) {
        case BridgeKind::CdcAcm:
            r.push_back(req(CLASS_IFACE_OUT, CDC_SET_CONTROL_LINE_STATE, uint16_t((dtr ? 1 : 0) | (rts ? 2 : 0)),
                            l.ctrlIface));
            break;
        case BridgeKind::Cp210x:
            // High byte = which lines to change, low byte = new state.
            r.push_back(req(VENDOR_IFACE_OUT, CP_SET_MHS, uint16_t(0x0300 | (dtr ? 1 : 0) | (rts ? 2 : 0)),
                            l.ctrlIface));
            break;
        case BridgeKind::Ch34x: {
            uint8_t control = uint8_t((dtr ? CH_BIT_DTR : 0) | (rts ? CH_BIT_RTS : 0));
            r.push_back(req(VENDOR_DEV_OUT, CH_REQ_MODEM_CTRL, uint16_t(~control), 0));
            break;
        }
        case BridgeKind::Ftdi:
            // High byte = which lines to change (DTR 0x01, RTS 0x02), low byte = state.
            // Both lines in one request so the reset sequence has no glitches.
            r.push_back(req(VENDOR_DEV_OUT, FT_SET_MODEM_CTRL, uint16_t(0x0300 | (dtr ? 1 : 0) | (rts ? 2 : 0)),
                            l.ftdiIndex));
            break;
        default: break;
    }
    return r;
}

}  // namespace espflash
