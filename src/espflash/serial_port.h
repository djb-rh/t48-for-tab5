// What the flasher needs from "a serial connection to the target".
//
// On the Tab5 this is a USB serial device on the launcher's USB host port; on a PC
// (tools/hostflash) it is a POSIX tty or a TCP socket to the ROM simulator.
#pragma once

#include <cstddef>
#include <cstdint>

namespace espflash {

// How DTR/RTS reach the target, which decides the reset-to-bootloader sequence.
enum class ResetStyle : uint8_t {
    // USB-UART bridge with the usual two-transistor auto-reset circuit
    // (DTR -> IO0, RTS -> EN, both active low). CP210x, CH34x, FTDI...
    Classic,
    // Espressif's built-in USB-Serial/JTAG peripheral (ESP32-S3/C3/C6/H2/...,
    // VID 0x303A PID 0x1001). It interprets DTR/RTS itself.
    UsbJtagSerial,
    // No usable reset lines (TCP socket, ESP32-S2 ROM USB-OTG CDC, or a
    // board without auto-reset). The user must hold BOOT and reset by hand.
    None,
};

class SerialPort {
public:
    virtual ~SerialPort() = default;

    // Writes all bytes or returns false.
    virtual bool write(const uint8_t* data, size_t len) = 0;

    // Reads up to `max` bytes, waiting at most `timeoutMs` for the first byte.
    // Returns bytes read (0 on timeout) or -1 if the port is gone.
    virtual int read(uint8_t* buf, size_t max, uint32_t timeoutMs) = 0;

    // Discards anything already received.
    virtual void flushInput() = 0;

    // Changes the local baud rate. Ports where the baud rate is meaningless
    // (USB-Serial/JTAG, sockets) return true and do nothing.
    virtual bool setBaud(uint32_t baud) = 0;

    // Drives the modem control lines. `true` means asserted (the pin is
    // pulled LOW on the target side), matching pyserial/esptool.
    virtual bool setDtrRts(bool dtr, bool rts) = 0;

    virtual ResetStyle resetStyle() const = 0;

    // True when changing the baud rate is worthwhile (a real UART is in the path).
    virtual bool baudMatters() const = 0;
};

// Time source, so the protocol code runs unchanged on the Tab5 and on a PC.
class Clock {
public:
    virtual ~Clock() = default;
    virtual uint32_t millis() = 0;
    virtual void delayMs(uint32_t ms) = 0;
};

}  // namespace espflash
