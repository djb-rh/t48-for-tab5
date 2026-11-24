// USB-serial adapter knowledge, independent of any USB host stack:
//   * which driver a device needs (CDC-ACM, CP210x, CH34x, FTDI),
//   * where its bulk endpoints are (parsed from the configuration descriptor),
//   * the vendor control requests for line setup, baud rate and DTR/RTS.
//
// Request layouts follow the Linux drivers (cdc-acm.c, cp210x.c, ch341.c,
// ftdi_sio.c). The app's USB host glue just executes the requests this
// produces, so all of the bit-fiddling here is unit-tested on the PC.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "serial_port.h"

namespace espflash {

enum class BridgeKind : uint8_t { Unknown, CdcAcm, Cp210x, Ch34x, Ftdi };
const char* bridgeName(BridgeKind k);

constexpr uint16_t VID_ESPRESSIF = 0x303A;
constexpr uint16_t PID_USB_JTAG_SERIAL = 0x1001;
constexpr uint16_t VID_SILABS = 0x10C4;
constexpr uint16_t VID_WCH = 0x1A86;
constexpr uint16_t VID_FTDI = 0x0403;

struct UsbDeviceInfo {
    uint16_t vid = 0, pid = 0, bcdDevice = 0;
    uint8_t deviceClass = 0;
};

// What we found in the configuration descriptor.
struct SerialLayout {
    BridgeKind kind = BridgeKind::Unknown;
    uint8_t configValue = 1;
    uint8_t ctrlIface = 0;  // CDC: communication interface; vendor: the UART interface
    uint8_t dataIface = 0;
    uint8_t bulkIn = 0, bulkOut = 0;  // endpoint addresses (bulkIn has bit 7 set)
    uint16_t bulkInMax = 64, bulkOutMax = 64;
    uint8_t intIn = 0;  // CDC notification endpoint (unused but recorded)
    uint8_t numInterfaces = 0;
    // FTDI: wIndex for vendor requests (0 single-port, 1 = A, 2 = B ...).
    uint16_t ftdiIndex = 0;
    bool ftdiHighSpeedChip = false;  // FT2232H / FT4232H / FT232H: 120 MHz baud base
    // CH34x: chip version from CH341_REQ_READ_VERSION (first byte). The host
    // glue fills this in after running bridgeInitRequests().
    uint8_t ch34xVersion = 0x30;
};

// Parses a full configuration descriptor (wTotalLength bytes). Returns false
// if no usable serial interface is found.
bool parseSerialLayout(const UsbDeviceInfo& dev, const uint8_t* cfg, size_t len, SerialLayout& out);

ResetStyle resetStyleFor(const UsbDeviceInfo& dev, const SerialLayout& layout);

struct ControlRequest {
    uint8_t bmRequestType;
    uint8_t bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;   // OUT data length (<= 8) or IN length to read
    uint8_t data[8];
    bool in() const { return bmRequestType & 0x80; }
};

// Requests to run once after SET_CONFIGURATION.
std::vector<ControlRequest> bridgeInitRequests(const SerialLayout& l);
// Requests to set 8N1 at `baud`. Empty if the baud rate is not representable.
std::vector<ControlRequest> bridgeBaudRequests(const SerialLayout& l, uint32_t baud);
// Request(s) to set DTR/RTS (true = asserted = pin low on the target).
std::vector<ControlRequest> bridgeLineRequests(const SerialLayout& l, bool dtr, bool rts);

// Low-level helpers (exposed for tests).
uint16_t ch341BaudValue(uint32_t baud, bool& ok);
uint32_t ftdiDivisor(uint32_t baud, bool highSpeedChip);

// FTDI prefixes every IN packet with two modem-status bytes. Strips them in
// place from a buffer holding consecutive packets of `maxPacket` bytes and
// returns the payload length.
size_t ftdiStripStatus(uint8_t* buf, size_t len, size_t maxPacket);

}  // namespace espflash
