// Small portable MD5 (RFC 1321). Used to compare what we sent with the
// SPI_FLASH_MD5 digest the target's ROM computes over its flash.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace espflash {

class Md5 {
public:
    Md5() { reset(); }
    void reset();
    void update(const uint8_t* data, size_t len);
    void finish(uint8_t out[16]);
    // Convenience: lowercase 32-char hex digest. Finishes the hash.
    std::string hex();

private:
    void block(const uint8_t* p);
    uint32_t a_, b_, c_, d_;
    uint64_t bytes_;
    uint8_t buf_[64];
    size_t used_;
};

std::string toHex(const uint8_t* data, size_t len);

}  // namespace espflash
