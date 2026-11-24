// A USB serial adapter (CP210x, CH34x, FTDI, CDC-ACM) or an Espressif chip's own USB port on the USB-A port:
// what the ESP flasher (src/app/esp.cpp, src/espflash) talks through. The P4 Launcher build has it
// (launcher/app/usb_papp.cpp); the T48, a One ROM and a serial device share the port, one at a time.
#pragma once

#include <cstdint>
#include <string>

#include "../espflash/serial_port.h"

namespace usbdev {

struct SerialDevice {
  uint16_t vid = 0, pid = 0;
  std::string product;       // the device's own name, "" when it gives none
  std::string bridge;        // "CP210x", "CH34x", "FTDI", "CDC-ACM"
  bool espressif = false;    // an Espressif chip's own USB port: no UART in between
  bool usb_jtag = false;     // ... its USB-Serial/JTAG one (S3, C3, C6, H2: it resets the chip by itself)
};

bool serialAttached();
uint32_t serialGeneration();   // bumps on every attach
SerialDevice serialDevice();

// The port: one object for the app's life. With nothing attached its calls fail (read returns -1); it works
// again with the next device, which is how a chip that drops off the bus when reset is followed.
espflash::SerialPort &serialPort();

void fakeSerialForTests();     // the launcher app's esp=fake argument: an adapter that is not there

}  // namespace usbdev
