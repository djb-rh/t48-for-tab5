// ESP Web Tools manifest (https://esphome.github.io/esp-web-tools/):
//
//   {
//     "name": "My firmware", "version": "1.2.3",
//     "builds": [
//       { "chipFamily": "ESP32-S3",
//         "parts": [ { "path": "bootloader.bin", "offset": 0 },
//                    { "path": "partitions.bin", "offset": 32768 },
//                    { "path": "firmware.bin",   "offset": 65536 } ] }
//     ]
//   }
//
// Offsets may also be given as strings ("0x10000"). Paths are relative to the
// manifest, or absolute http(s) URLs (used only when importing from the web).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "chips.h"

namespace espflash {

struct ManifestPart {
    std::string path;
    uint32_t offset = 0;
};

struct ManifestBuild {
    std::string chipFamily;  // as written in the manifest; "*" = any chip (extension)
    std::vector<ManifestPart> parts;
};

struct Manifest {
    std::string name;
    std::string version;
    bool eraseOnInstall = false;  // "new_install_prompt_erase" (informational)
    std::vector<ManifestBuild> builds;

    // Build for this chip, or nullptr.
    const ManifestBuild* buildFor(ChipId chip) const;
    // Comma-separated chip families, for error messages / UI.
    std::string families() const;
};

// Parses manifest JSON. On failure returns false and sets `error`.
bool parseManifest(const char* json, size_t len, Manifest& out, std::string& error);

// Serialises a manifest back to JSON (used when a manifest is generated for a
// single uploaded .bin or rewritten after a web import).
std::string manifestToJson(const Manifest& m);

// Parses "0x1000", "4096", "64K". Returns false on garbage.
bool parseOffset(const std::string& s, uint32_t& out);

}  // namespace espflash
