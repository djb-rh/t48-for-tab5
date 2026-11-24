// One complete "flash this manifest onto whatever is plugged in" run.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "manifest.h"
#include "rom_loader.h"
#include "serial_port.h"

namespace espflash {

class FileReader {
public:
    virtual ~FileReader() = default;
    virtual uint32_t size() = 0;
    // Returns bytes read, 0 at EOF, -1 on error.
    virtual int read(uint8_t* buf, size_t len) = 0;
};

// Opens manifest part paths (relative to the manifest's folder).
class FileSource {
public:
    virtual ~FileSource() = default;
    virtual std::unique_ptr<FileReader> open(const std::string& path) = 0;
};

// Supplies the serial port. USB targets can drop off the bus and come back
// during a reset (ESP32-S3/C3 USB-Serial/JTAG), so the job may ask again.
class PortProvider {
public:
    virtual ~PortProvider() = default;
    // Waits up to `timeoutMs` for a usable port; nullptr if none.
    virtual SerialPort* acquire(uint32_t timeoutMs) = 0;
};

enum class Stage : uint8_t {
    Idle,
    Connecting,
    Detecting,
    Preparing,
    Erasing,
    Writing,
    Verifying,
    Resetting,
    Done,
    Failed,
};
const char* stageName(Stage s);

class JobObserver {
public:
    virtual ~JobObserver() = default;
    virtual void onStage(Stage, const char* detail) {}
    // Bytes written so far across all parts / total bytes to write.
    virtual void onProgress(uint32_t done, uint32_t total) {}
    virtual void onLog(const char* line) {}
};

struct JobOptions {
    // Baud rate to switch to after connecting (UART bridges only). 0 = stay at 115200.
    uint32_t baud = 921600;
    // Flash size given to the ROM (SPI_SET_PARAMS). Only bounds-checks writes;
    // 16 MB accepts every normal image. See docs/protocol-notes.md.
    uint32_t flashSize = 16 * 1024 * 1024;
    // False: nothing is erased or written; the parts are only compared with what the flash holds (verify).
    bool write = true;
    bool verify = true;
    bool resetAfter = true;
    // Refuse images whose header names a different chip than the target.
    bool checkImageChip = true;
};

struct JobResult {
    bool ok = false;
    std::string error;
    const ChipInfo* chip = nullptr;
    uint32_t bytesWritten = 0;
    uint32_t millis = 0;
    bool hasMac = false;   // runProbe: the factory MAC address was read
    uint8_t mac[6] = {};
};

JobResult runFlashJob(const Manifest& manifest, FileSource& files, PortProvider& ports, Clock& clock,
                      JobObserver& obs, const JobOptions& opt = JobOptions());

// Connects, says which chip answers (and its MAC address where known), and lets it run again. Writes nothing.
JobResult runProbe(PortProvider& ports, Clock& clock, JobObserver& obs, bool resetAfter = true);

// Checks an ESP image header (first bytes of a part) against the chip.
// Returns true if it's not an app/bootloader image or if it matches.
bool imageMatchesChip(const uint8_t* hdr, size_t len, const ChipInfo& chip, std::string& why);

}  // namespace espflash
