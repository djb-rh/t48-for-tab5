// Host unit tests for src/espflash:  tools/esp/run_tests.sh
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "chips.h"
#include "flash_job.h"
#include "manifest.h"
#include "md5.h"
#include "rom_loader.h"
#include "slip.h"
#include "usb_bridge.h"

using namespace espflash;

void setUp() {}
void tearDown() {}

// ------------------------------------------------------------------ SLIP

static void test_slip_roundtrip_with_escapes() {
    const uint8_t data[] = {0x01, 0xC0, 0x02, 0xDB, 0xC0, 0xDB, 0x03};
    std::vector<uint8_t> enc;
    slipEncode(data, sizeof data, enc);
    const uint8_t expect[] = {0xC0, 0x01, 0xDB, 0xDC, 0x02, 0xDB, 0xDD, 0xDB, 0xDC, 0xDB, 0xDD, 0x03, 0xC0};
    TEST_ASSERT_EQUAL(sizeof expect, enc.size());
    TEST_ASSERT_EQUAL_MEMORY(expect, enc.data(), sizeof expect);

    SlipDecoder dec;
    int packets = 0;
    for (uint8_t b : enc) {
        if (dec.push(b)) {
            ++packets;
            TEST_ASSERT_EQUAL(sizeof data, dec.packet().size());
            TEST_ASSERT_EQUAL_MEMORY(data, dec.packet().data(), sizeof data);
        }
    }
    TEST_ASSERT_EQUAL(1, packets);
}

static void test_slip_ignores_noise_between_frames() {
    // Boot log text before the frame, and a doubled delimiter.
    std::string noise = "rst:0x1 (POWERON),boot:0x3 (DOWNLOAD(USB/UART0))\r\n";
    std::vector<uint8_t> stream(noise.begin(), noise.end());
    stream.push_back(0xC0);
    stream.push_back(0xC0);
    stream.push_back(0x42);
    stream.push_back(0xC0);
    SlipDecoder dec;
    int packets = 0;
    for (uint8_t b : stream)
        if (dec.push(b)) {
            ++packets;
            TEST_ASSERT_EQUAL(1, dec.packet().size());
            TEST_ASSERT_EQUAL_HEX8(0x42, dec.packet()[0]);
        }
    TEST_ASSERT_EQUAL(1, packets);
}

static void test_slip_bad_escape_drops_frame() {
    const uint8_t stream[] = {0xC0, 0x01, 0xDB, 0x55, 0x02, 0xC0, 0xC0, 0x07, 0xC0};
    SlipDecoder dec;
    std::vector<std::vector<uint8_t>> got;
    for (uint8_t b : stream)
        if (dec.push(b)) got.push_back(dec.packet());
    TEST_ASSERT_EQUAL(1, got.size());
    TEST_ASSERT_EQUAL_HEX8(0x07, got[0][0]);
    TEST_ASSERT_EQUAL(1, dec.errors());
}

// ------------------------------------------------------------------ MD5

static std::string md5of(const std::string& s) {
    Md5 m;
    m.update(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    return m.hex();
}

static void test_md5_rfc1321_vectors() {
    TEST_ASSERT_EQUAL_STRING("d41d8cd98f00b204e9800998ecf8427e", md5of("").c_str());
    TEST_ASSERT_EQUAL_STRING("0cc175b9c0f1b6a831c399e269772661", md5of("a").c_str());
    TEST_ASSERT_EQUAL_STRING("900150983cd24fb0d6963f7d28e17f72", md5of("abc").c_str());
    TEST_ASSERT_EQUAL_STRING("f96b697d7cb7938d525a2f31aaf161d0", md5of("message digest").c_str());
    TEST_ASSERT_EQUAL_STRING(
        "57edf4a22be3c955ac49da2e2107b67a",
        md5of("12345678901234567890123456789012345678901234567890123456789012345678901234567890").c_str());
}

static void test_md5_incremental_matches_oneshot() {
    std::string s;
    for (int i = 0; i < 5000; ++i) s.push_back(char(i * 7));
    Md5 m;
    for (size_t i = 0; i < s.size(); i += 37)
        m.update(reinterpret_cast<const uint8_t*>(s.data()) + i, std::min<size_t>(37, s.size() - i));
    TEST_ASSERT_EQUAL_STRING(md5of(s).c_str(), m.hex().c_str());
}

// ------------------------------------------------------------------ protocol bits

static void test_checksum_seed_is_0xEF() {
    TEST_ASSERT_EQUAL_HEX8(0xEF, RomLoader::checksum(nullptr, 0));
    const uint8_t d[] = {0xEF};
    TEST_ASSERT_EQUAL_HEX8(0x00, RomLoader::checksum(d, 1));
    const uint8_t e[] = {0x01, 0x02, 0x04};
    TEST_ASSERT_EQUAL_HEX8(0xEF ^ 0x07, RomLoader::checksum(e, 3));
}

static void test_timeout_scaling() {
    TEST_ASSERT_EQUAL(DEFAULT_TIMEOUT_MS, timeoutPerMb(ERASE_MS_PER_MB, 1000));
    TEST_ASSERT_EQUAL(40000, timeoutPerMb(ERASE_MS_PER_MB, 1000000));
    TEST_ASSERT_EQUAL(160000, timeoutPerMb(ERASE_MS_PER_MB, 4000000));
}

// ------------------------------------------------------------------ chips

static void test_chip_lookup() {
    TEST_ASSERT_EQUAL(ChipId::Esp32, chipByMagic(0x00F01D83)->id);
    TEST_ASSERT_EQUAL(ChipId::Esp32S2, chipByMagic(0x000007C6)->id);
    TEST_ASSERT_NULL(chipByMagic(0x12345678));
    TEST_ASSERT_NULL(chipByMagic(0));
    TEST_ASSERT_EQUAL(ChipId::Esp32S3, chipBySecurityId(9)->id);
    TEST_ASSERT_EQUAL(ChipId::Esp32C3, chipBySecurityId(5)->id);
    TEST_ASSERT_EQUAL(ChipId::Esp32C6, chipBySecurityId(13)->id);
    TEST_ASSERT_NULL(chipBySecurityId(0xFFFF));
    TEST_ASSERT_EQUAL(ChipId::Esp32S3, chipByFamily("esp32-s3")->id);
    TEST_ASSERT_EQUAL(ChipId::Esp32, chipByFamily("ESP32")->id);
    TEST_ASSERT_NULL(chipByFamily("ESP32S3"));  // ESP Web Tools always uses the dash
    TEST_ASSERT_FALSE(chipInfo(ChipId::Esp8266)->supported);
    TEST_ASSERT_EQUAL_HEX32(0x1000, chipInfo(ChipId::Esp32)->bootloaderOffset);
    TEST_ASSERT_FALSE(chipInfo(ChipId::Esp32)->romFlashBeginHasEncryptFlag);
    TEST_ASSERT_TRUE(chipInfo(ChipId::Esp32S3)->romFlashBeginHasEncryptFlag);
}

static void test_image_chip_check() {
    uint8_t hdr[24] = {0xE9, 3, 2, 0x20};
    hdr[12] = 9;  // ESP32-S3
    std::string why;
    TEST_ASSERT_TRUE(imageMatchesChip(hdr, sizeof hdr, *chipInfo(ChipId::Esp32S3), why));
    TEST_ASSERT_FALSE(imageMatchesChip(hdr, sizeof hdr, *chipInfo(ChipId::Esp32C3), why));
    TEST_ASSERT_TRUE(why.find("chip id 9") != std::string::npos);
    hdr[12] = 0;  // classic ESP32
    TEST_ASSERT_TRUE(imageMatchesChip(hdr, sizeof hdr, *chipInfo(ChipId::Esp32), why));
    // Not an image (partition table starts 0xAA 0x50): no opinion.
    uint8_t pt[24] = {0xAA, 0x50};
    TEST_ASSERT_TRUE(imageMatchesChip(pt, sizeof pt, *chipInfo(ChipId::Esp32C3), why));
}

// ------------------------------------------------------------------ manifest

static void test_parse_offset() {
    uint32_t v;
    TEST_ASSERT_TRUE(parseOffset("0x10000", v));
    TEST_ASSERT_EQUAL_HEX32(0x10000, v);
    TEST_ASSERT_TRUE(parseOffset("4096", v));
    TEST_ASSERT_EQUAL(4096, v);
    TEST_ASSERT_TRUE(parseOffset("64K", v));
    TEST_ASSERT_EQUAL(65536, v);
    TEST_ASSERT_TRUE(parseOffset(" 0x1_0000 ", v));
    TEST_ASSERT_EQUAL_HEX32(0x10000, v);
    TEST_ASSERT_TRUE(parseOffset("0xABCDEF", v));
    TEST_ASSERT_EQUAL_HEX32(0xABCDEF, v);
    TEST_ASSERT_FALSE(parseOffset("", v));
    TEST_ASSERT_FALSE(parseOffset("0x", v));
    TEST_ASSERT_FALSE(parseOffset("12z", v));
    TEST_ASSERT_FALSE(parseOffset("0x100000000", v));
}

static const char* kManifest = R"({
  "name": "Test FW", "version": "1.0", "new_install_prompt_erase": true,
  "builds": [
    {"chipFamily": "ESP32", "parts": [
        {"path": "bootloader.bin", "offset": 4096},
        {"path": "partitions.bin", "offset": "0x8000"},
        {"path": "app.bin", "offset": 65536}]},
    {"chipFamily": "ESP32-S3", "parts": [{"path": "merged.bin", "offset": 0}]}
  ]})";

static void test_manifest_parse() {
    Manifest m;
    std::string err;
    TEST_ASSERT_TRUE_MESSAGE(parseManifest(kManifest, strlen(kManifest), m, err), err.c_str());
    TEST_ASSERT_EQUAL_STRING("Test FW", m.name.c_str());
    TEST_ASSERT_TRUE(m.eraseOnInstall);
    TEST_ASSERT_EQUAL(2, m.builds.size());
    const ManifestBuild* b = m.buildFor(ChipId::Esp32);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_EQUAL(3, b->parts.size());
    TEST_ASSERT_EQUAL_HEX32(0x8000, b->parts[1].offset);
    TEST_ASSERT_NOT_NULL(m.buildFor(ChipId::Esp32S3));
    TEST_ASSERT_NULL(m.buildFor(ChipId::Esp32C3));
    TEST_ASSERT_EQUAL_STRING("ESP32, ESP32-S3", m.families().c_str());
}

static void test_manifest_roundtrip_and_wildcard() {
    Manifest m;
    m.name = "single";
    ManifestBuild b;
    b.chipFamily = "*";
    b.parts.push_back({"fw.bin", 0x10000});
    m.builds.push_back(b);
    std::string json = manifestToJson(m), err;
    Manifest back;
    TEST_ASSERT_TRUE_MESSAGE(parseManifest(json.data(), json.size(), back, err), err.c_str());
    TEST_ASSERT_EQUAL_STRING("single", back.name.c_str());
    TEST_ASSERT_NOT_NULL(back.buildFor(ChipId::Esp32C6));
    TEST_ASSERT_EQUAL_HEX32(0x10000, back.buildFor(ChipId::Esp32)->parts[0].offset);
}

static void test_manifest_errors() {
    Manifest m;
    std::string err;
    TEST_ASSERT_FALSE(parseManifest("{", 1, m, err));
    const char* noBuilds = R"({"name":"x"})";
    TEST_ASSERT_FALSE(parseManifest(noBuilds, strlen(noBuilds), m, err));
    TEST_ASSERT_TRUE(err.find("builds") != std::string::npos);
    const char* noOffset = R"({"builds":[{"chipFamily":"ESP32","parts":[{"path":"a.bin"}]}]})";
    TEST_ASSERT_FALSE(parseManifest(noOffset, strlen(noOffset), m, err));
    const char* badOffset = R"({"builds":[{"chipFamily":"ESP32","parts":[{"path":"a.bin","offset":"zz"}]}]})";
    TEST_ASSERT_FALSE(parseManifest(badOffset, strlen(badOffset), m, err));
}

// ------------------------------------------------------------------ USB bridges

// CP2102: one vendor interface with a bulk pair.
static const uint8_t kCp2102Cfg[] = {
    9, 2, 32, 0, 1, 1, 0, 0x80, 50,              // config, 1 interface, value 1
    9, 4, 0, 0, 2, 0xFF, 0, 0, 2,                // interface 0, vendor class
    7, 5, 0x81, 2, 64, 0, 0,                     // bulk IN
    7, 5, 0x01, 2, 64, 0, 0,                     // bulk OUT
};

// ESP32-S3 USB-Serial/JTAG: IAD + CDC comm (with functional descs) + CDC data + vendor JTAG.
static const uint8_t kEspUsbJtagCfg[] = {
    9, 2, 98, 0, 3, 1, 0, 0xC0, 250,
    8, 0x0B, 0, 2, 2, 2, 0, 0,                   // IAD
    9, 4, 0, 0, 1, 2, 2, 0, 0,                   // CDC comm, protocol 0 (not V.250!)
    5, 0x24, 0x00, 0x10, 0x01,                   // header FD
    4, 0x24, 0x02, 0x02,                         // ACM FD
    5, 0x24, 0x06, 0x00, 0x01,                   // union FD
    5, 0x24, 0x01, 0x03, 0x01,                   // call mgmt FD
    7, 5, 0x82, 3, 64, 0, 1,                     // interrupt IN
    9, 4, 1, 0, 2, 0x0A, 0, 0, 0,                // CDC data
    7, 5, 0x01, 2, 64, 0, 0,
    7, 5, 0x81, 2, 64, 0, 0,
    9, 4, 2, 0, 2, 0xFF, 0xFF, 1, 0,             // JTAG (vendor)
    7, 5, 0x02, 2, 64, 0, 0,
    7, 5, 0x83, 2, 64, 0, 0,
};

// FT2232H (ESP-Prog): two vendor interfaces.
static const uint8_t kFt2232Cfg[] = {
    9, 2, 55, 0, 2, 1, 0, 0x80, 50,
    9, 4, 0, 0, 2, 0xFF, 0xFF, 0xFF, 2,
    7, 5, 0x81, 2, 64, 0, 0,
    7, 5, 0x02, 2, 64, 0, 0,
    9, 4, 1, 0, 2, 0xFF, 0xFF, 0xFF, 2,
    7, 5, 0x83, 2, 64, 0, 0,
    7, 5, 0x04, 2, 64, 0, 0,
};

static void test_layout_cp2102() {
    UsbDeviceInfo dev;
    dev.vid = VID_SILABS;
    dev.pid = 0xEA60;
    SerialLayout l;
    TEST_ASSERT_TRUE(parseSerialLayout(dev, kCp2102Cfg, sizeof kCp2102Cfg, l));
    TEST_ASSERT_EQUAL(BridgeKind::Cp210x, l.kind);
    TEST_ASSERT_EQUAL_HEX8(0x81, l.bulkIn);
    TEST_ASSERT_EQUAL_HEX8(0x01, l.bulkOut);
    TEST_ASSERT_EQUAL(1, l.configValue);
    TEST_ASSERT_EQUAL(ResetStyle::Classic, resetStyleFor(dev, l));
}

static void test_layout_esp_usb_jtag() {
    UsbDeviceInfo dev;
    dev.vid = VID_ESPRESSIF;
    dev.pid = PID_USB_JTAG_SERIAL;
    dev.deviceClass = 0xEF;
    SerialLayout l;
    TEST_ASSERT_TRUE(parseSerialLayout(dev, kEspUsbJtagCfg, sizeof kEspUsbJtagCfg, l));
    TEST_ASSERT_EQUAL(BridgeKind::CdcAcm, l.kind);
    TEST_ASSERT_EQUAL(0, l.ctrlIface);
    TEST_ASSERT_EQUAL(1, l.dataIface);
    TEST_ASSERT_EQUAL_HEX8(0x81, l.bulkIn);
    TEST_ASSERT_EQUAL_HEX8(0x01, l.bulkOut);
    TEST_ASSERT_EQUAL_HEX8(0x82, l.intIn);
    TEST_ASSERT_EQUAL(ResetStyle::UsbJtagSerial, resetStyleFor(dev, l));
}

static void test_layout_ft2232_uses_port_b() {
    UsbDeviceInfo dev;
    dev.vid = VID_FTDI;
    dev.pid = 0x6010;
    dev.bcdDevice = 0x0700;
    SerialLayout l;
    TEST_ASSERT_TRUE(parseSerialLayout(dev, kFt2232Cfg, sizeof kFt2232Cfg, l));
    TEST_ASSERT_EQUAL(BridgeKind::Ftdi, l.kind);
    TEST_ASSERT_EQUAL(1, l.ctrlIface);
    TEST_ASSERT_EQUAL(2, l.ftdiIndex);
    TEST_ASSERT_EQUAL_HEX8(0x83, l.bulkIn);
    TEST_ASSERT_TRUE(l.ftdiHighSpeedChip);
}

static void test_layout_unknown_vendor_rejected() {
    UsbDeviceInfo dev;
    dev.vid = 0x1234;
    SerialLayout l;
    TEST_ASSERT_FALSE(parseSerialLayout(dev, kCp2102Cfg, sizeof kCp2102Cfg, l));
}

// Decodes a CH341 divisor value back to the baud rate it produces.
static double ch341Rate(uint16_t v) {
    unsigned ps = v & 3, fact = (v >> 2) & 1, div = 0x100 - (v >> 8);
    double clkDiv = double(1u << (12 - 3 * ps - fact));
    return 48e6 / (clkDiv * div);
}

static void test_ch341_divisor() {
    bool ok;
    // Known value (matches the table in older Linux drivers).
    TEST_ASSERT_EQUAL_HEX16(0xCC03, ch341BaudValue(115200, ok));
    TEST_ASSERT_TRUE(ok);
    const uint32_t rates[] = {9600, 57600, 115200, 230400, 460800, 921600, 1500000, 2000000};
    for (uint32_t r : rates) {
        uint16_t v = ch341BaudValue(r, ok);
        TEST_ASSERT_TRUE(ok);
        double err = (ch341Rate(v) - r) / r;
        if (err < 0) err = -err;
        char msg[64];
        snprintf(msg, sizeof msg, "baud %u -> 0x%04x (%.0f)", unsigned(r), v, ch341Rate(v));
        TEST_ASSERT_TRUE_MESSAGE(err < 0.02, msg);
    }
}

static void test_ftdi_divisor() {
    TEST_ASSERT_EQUAL_HEX32(0x001A, ftdiDivisor(115200, false));  // 26
    TEST_ASSERT_EQUAL_HEX32(0x8003, ftdiDivisor(921600, false));  // 3.25
    TEST_ASSERT_EQUAL_HEX32(0x0000, ftdiDivisor(3000000, false));
    TEST_ASSERT_EQUAL_HEX32(0x2C068, ftdiDivisor(115200, true));  // 104.125 @ 12 MHz, /2.5 off
}

static void test_ftdi_strip_status() {
    // Two 64-byte packets and a short one.
    std::vector<uint8_t> buf;
    for (int p = 0; p < 2; ++p) {
        buf.push_back(0x31);
        buf.push_back(0x60);
        for (int i = 0; i < 62; ++i) buf.push_back(uint8_t(p * 62 + i));
    }
    buf.push_back(0x31);
    buf.push_back(0x60);
    buf.push_back(0xAA);
    size_t n = ftdiStripStatus(buf.data(), buf.size(), 64);
    TEST_ASSERT_EQUAL(125, n);
    for (int i = 0; i < 124; ++i) TEST_ASSERT_EQUAL_HEX8(uint8_t(i), buf[i]);
    TEST_ASSERT_EQUAL_HEX8(0xAA, buf[124]);
    // Status-only packet (no data).
    uint8_t only[2] = {0x31, 0x60};
    TEST_ASSERT_EQUAL(0, ftdiStripStatus(only, 2, 64));
}

static void test_line_requests() {
    SerialLayout l;
    l.kind = BridgeKind::CdcAcm;
    l.ctrlIface = 2;
    auto r = bridgeLineRequests(l, true, false);
    TEST_ASSERT_EQUAL(1, r.size());
    TEST_ASSERT_EQUAL_HEX8(0x21, r[0].bmRequestType);
    TEST_ASSERT_EQUAL_HEX8(0x22, r[0].bRequest);
    TEST_ASSERT_EQUAL_HEX16(0x0001, r[0].wValue);
    TEST_ASSERT_EQUAL(2, r[0].wIndex);

    l.kind = BridgeKind::Cp210x;
    l.ctrlIface = 0;
    r = bridgeLineRequests(l, false, true);
    TEST_ASSERT_EQUAL_HEX8(0x41, r[0].bmRequestType);
    TEST_ASSERT_EQUAL_HEX8(0x07, r[0].bRequest);
    TEST_ASSERT_EQUAL_HEX16(0x0302, r[0].wValue);

    l.kind = BridgeKind::Ch34x;
    r = bridgeLineRequests(l, true, true);
    TEST_ASSERT_EQUAL_HEX8(0xA4, r[0].bRequest);
    TEST_ASSERT_EQUAL_HEX16(0xFF9F, r[0].wValue);  // ~(DTR|RTS) = ~0x60
    r = bridgeLineRequests(l, false, false);
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, r[0].wValue);

    l.kind = BridgeKind::Ftdi;
    l.ftdiIndex = 2;
    r = bridgeLineRequests(l, true, true);
    TEST_ASSERT_EQUAL(1, r.size());
    TEST_ASSERT_EQUAL_HEX16(0x0303, r[0].wValue);
    TEST_ASSERT_EQUAL(2, r[0].wIndex);
}

static void test_baud_requests() {
    SerialLayout l;
    l.kind = BridgeKind::CdcAcm;
    auto r = bridgeBaudRequests(l, 921600);
    TEST_ASSERT_EQUAL(1, r.size());
    TEST_ASSERT_EQUAL(7, r[0].wLength);
    const uint8_t lc[7] = {0x00, 0x10, 0x0E, 0x00, 0, 0, 8};
    TEST_ASSERT_EQUAL_MEMORY(lc, r[0].data, 7);

    l.kind = BridgeKind::Cp210x;
    r = bridgeBaudRequests(l, 115200);
    TEST_ASSERT_EQUAL_HEX8(0x1E, r[0].bRequest);
    TEST_ASSERT_EQUAL(4, r[0].wLength);
    TEST_ASSERT_EQUAL_HEX8(0x00, r[0].data[0]);
    TEST_ASSERT_EQUAL_HEX8(0xC2, r[0].data[1]);
    TEST_ASSERT_EQUAL_HEX8(0x01, r[0].data[2]);

    l.kind = BridgeKind::Ch34x;
    l.ch34xVersion = 0x31;
    r = bridgeBaudRequests(l, 115200);
    TEST_ASSERT_EQUAL(2, r.size());
    TEST_ASSERT_EQUAL_HEX16(0x1312, r[0].wValue);
    TEST_ASSERT_EQUAL_HEX16(0xCC83, r[0].wIndex);
    TEST_ASSERT_EQUAL_HEX16(0x2518, r[1].wValue);
    TEST_ASSERT_EQUAL_HEX16(0x00C3, r[1].wIndex);
    l.ch34xVersion = 0x27;  // old part: no bit 7, no LCR write
    r = bridgeBaudRequests(l, 115200);
    TEST_ASSERT_EQUAL(1, r.size());
    TEST_ASSERT_EQUAL_HEX16(0xCC03, r[0].wIndex);

    l.kind = BridgeKind::Ftdi;
    l.ftdiIndex = 2;
    l.ftdiHighSpeedChip = true;
    r = bridgeBaudRequests(l, 115200);
    TEST_ASSERT_EQUAL_HEX16(0xC068, r[0].wValue);
    TEST_ASSERT_EQUAL_HEX16(0x0202, r[0].wIndex);  // (divisor>>16)<<8 | port
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_slip_roundtrip_with_escapes);
    RUN_TEST(test_slip_ignores_noise_between_frames);
    RUN_TEST(test_slip_bad_escape_drops_frame);
    RUN_TEST(test_md5_rfc1321_vectors);
    RUN_TEST(test_md5_incremental_matches_oneshot);
    RUN_TEST(test_checksum_seed_is_0xEF);
    RUN_TEST(test_timeout_scaling);
    RUN_TEST(test_chip_lookup);
    RUN_TEST(test_image_chip_check);
    RUN_TEST(test_parse_offset);
    RUN_TEST(test_manifest_parse);
    RUN_TEST(test_manifest_roundtrip_and_wildcard);
    RUN_TEST(test_manifest_errors);
    RUN_TEST(test_layout_cp2102);
    RUN_TEST(test_layout_esp_usb_jtag);
    RUN_TEST(test_layout_ft2232_uses_port_b);
    RUN_TEST(test_layout_unknown_vendor_rejected);
    RUN_TEST(test_ch341_divisor);
    RUN_TEST(test_ftdi_divisor);
    RUN_TEST(test_ftdi_strip_status);
    RUN_TEST(test_line_requests);
    RUN_TEST(test_baud_requests);
    return UNITY_END();
}
