// hostflash: the app's ESP flashing code (src/espflash), built for a PC.
//
// The same espflash library as the app, with a POSIX serial port or TCP
// socket underneath. Uses:
//   * run the core against tools/esp/sim/esp_rom_sim.py (see tools/esp/run_tests.sh)
//   * flash a real board from Linux/macOS through a USB-UART adapter, to
//     check the protocol layer on hardware independently of the Tab5.
//
//   hostflash --port /dev/ttyUSB0 --manifest path/to/manifest.json
//   hostflash --port socket://127.0.0.1:5555 --bin app.bin@0x10000 --bin part.bin@0x8000
//   hostflash --port /dev/ttyACM0 --usb-jtag --manifest m.json   (ESP32-S3/C3 native USB)

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <IOKit/serial/ioss.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "flash_job.h"
#include "manifest.h"

using namespace espflash;

namespace {

class PosixClock : public Clock {
public:
    uint32_t millis() override {
        timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return uint32_t(uint64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000);
    }
    void delayMs(uint32_t ms) override { usleep(ms * 1000); }
};

class FdPort : public SerialPort {
public:
    FdPort(int fd, bool isTty, ResetStyle style) : fd_(fd), tty_(isTty), style_(style) {}
    ~FdPort() override { close(fd_); }

    bool write(const uint8_t* d, size_t len) override {
        while (len) {
            ssize_t n = ::write(fd_, d, len);
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                return false;
            }
            d += n;
            len -= size_t(n);
        }
        return true;
    }
    int read(uint8_t* buf, size_t max, uint32_t timeoutMs) override {
        pollfd p{fd_, POLLIN, 0};
        int r = poll(&p, 1, int(timeoutMs));
        if (r < 0) return errno == EINTR ? 0 : -1;
        if (r == 0) return 0;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            if (!(p.revents & POLLIN)) return -1;
        }
        ssize_t n = ::read(fd_, buf, max);
        if (n == 0) return -1;  // EOF: socket closed / device gone
        if (n < 0) return (errno == EAGAIN || errno == EINTR) ? 0 : -1;
        return int(n);
    }
    void flushInput() override {
        if (tty_) {
            tcflush(fd_, TCIFLUSH);
            return;
        }
        uint8_t b[256];
        while (read(b, sizeof b, 0) > 0) {
        }
    }
    bool setBaud(uint32_t baud) override {
        if (!tty_) return true;
#ifdef __APPLE__
        // macOS has no B460800 and up: any rate goes through IOSSIOSPEED.
        speed_t s = baud;
        return ioctl(fd_, IOSSIOSPEED, &s) == 0;
#else
        termios t;
        if (tcgetattr(fd_, &t) != 0) return false;
        speed_t s;
        switch (baud) {
            case 115200: s = B115200; break;
            case 230400: s = B230400; break;
            case 460800: s = B460800; break;
            case 921600: s = B921600; break;
            default: return false;
        }
        cfsetispeed(&t, s);
        cfsetospeed(&t, s);
        return tcsetattr(fd_, TCSANOW, &t) == 0;
#endif
    }
    bool setDtrRts(bool dtr, bool rts) override {
        if (!tty_) return true;
        int st = 0;
        if (ioctl(fd_, TIOCMGET, &st) != 0) return false;
        st = dtr ? (st | TIOCM_DTR) : (st & ~TIOCM_DTR);
        st = rts ? (st | TIOCM_RTS) : (st & ~TIOCM_RTS);
        return ioctl(fd_, TIOCMSET, &st) == 0;
    }
    ResetStyle resetStyle() const override { return style_; }
    bool baudMatters() const override { return tty_ && style_ == ResetStyle::Classic; }

private:
    int fd_;
    bool tty_;
    ResetStyle style_;
};

std::unique_ptr<SerialPort> openPort(const std::string& spec, ResetStyle style) {
    const std::string pfx = "socket://";
    if (spec.compare(0, pfx.size(), pfx) == 0) {
        std::string hp = spec.substr(pfx.size());
        size_t colon = hp.rfind(':');
        if (colon == std::string::npos) return nullptr;
        std::string host = hp.substr(0, colon), port = hp.substr(colon + 1);
        addrinfo hints{}, *res = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0) return nullptr;
        int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (fd < 0 || ::connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
            freeaddrinfo(res);
            if (fd >= 0) close(fd);
            return nullptr;
        }
        freeaddrinfo(res);
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        return std::unique_ptr<SerialPort>(new FdPort(fd, false, ResetStyle::None));
    }
    int fd = open(spec.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) return nullptr;
    termios t;
    if (tcgetattr(fd, &t) != 0) {
        close(fd);
        return nullptr;
    }
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cflag &= ~CRTSCTS;
    t.c_cflag &= ~HUPCL;
    cfsetispeed(&t, B115200);
    cfsetospeed(&t, B115200);
    tcsetattr(fd, TCSANOW, &t);
    return std::unique_ptr<SerialPort>(new FdPort(fd, true, style));
}

class OnePort : public PortProvider {
public:
    OnePort(std::string spec, ResetStyle style) : spec_(std::move(spec)), style_(style) {}
    SerialPort* acquire(uint32_t timeoutMs) override {
        if (port_) return port_.get();
        PosixClock c;
        uint32_t t0 = c.millis();
        do {
            port_ = openPort(spec_, style_);
            if (port_) return port_.get();
            c.delayMs(100);
        } while (c.millis() - t0 < timeoutMs);
        return nullptr;
    }
    // Called when the job reports the port vanished.
    void drop() { port_.reset(); }

private:
    std::string spec_;
    ResetStyle style_;
    std::unique_ptr<SerialPort> port_;
};

class StdFileReader : public FileReader {
public:
    explicit StdFileReader(const std::string& p) : f_(p, std::ios::binary) {
        if (f_) {
            f_.seekg(0, std::ios::end);
            size_ = uint32_t(f_.tellg());
            f_.seekg(0);
        }
    }
    bool ok() const { return bool(f_); }
    uint32_t size() override { return size_; }
    int read(uint8_t* buf, size_t len) override {
        f_.read(reinterpret_cast<char*>(buf), std::streamsize(len));
        return int(f_.gcount());
    }

private:
    std::ifstream f_;
    uint32_t size_ = 0;
};

class DirSource : public FileSource {
public:
    explicit DirSource(std::string dir) : dir_(std::move(dir)) {}
    std::unique_ptr<FileReader> open(const std::string& path) override {
        std::string full = (!path.empty() && path[0] == '/') || dir_.empty() ? path : dir_ + "/" + path;
        auto r = std::unique_ptr<StdFileReader>(new StdFileReader(full));
        if (!r->ok()) return nullptr;
        return r;
    }

private:
    std::string dir_;
};

class ConsoleObserver : public JobObserver {
public:
    explicit ConsoleObserver(bool verbose) : verbose_(verbose) {}
    void onStage(Stage s, const char* detail) override {
        if (lastPct_ >= 0) {
            fprintf(stderr, "\n");
            lastPct_ = -1;
        }
        fprintf(stderr, "[%s] %s\n", stageName(s), detail);
    }
    void onProgress(uint32_t done, uint32_t total) override {
        int pct = total ? int(uint64_t(done) * 100 / total) : 100;
        if (pct != lastPct_) {
            fprintf(stderr, "\r  %3d%% (%u / %u bytes)", pct, unsigned(done), unsigned(total));
            lastPct_ = pct;
        }
    }
    void onLog(const char* line) override {
        if (verbose_) fprintf(stderr, "%s  %s\n", lastPct_ >= 0 ? "\n" : "", line);
    }

private:
    bool verbose_;
    int lastPct_ = -1;
};

void usage() {
    fprintf(stderr,
            "usage: hostflash --port <tty|socket://host:port> (--manifest m.json | --bin file@offset ...)\n"
            "                 [--usb-jtag] [--no-reset] [--baud N] [--no-verify] [--verify-only] [-v]\n"
            "       hostflash --port <...> --probe      (which chip answers, and its MAC address)\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string port, manifestPath;
    std::vector<std::string> bins;
    ResetStyle style = ResetStyle::Classic;
    JobOptions opt;
    bool verbose = false, probe = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                usage();
                exit(2);
            }
            return argv[++i];
        };
        if (a == "--port") port = next();
        else if (a == "--manifest") manifestPath = next();
        else if (a == "--bin") bins.push_back(next());
        else if (a == "--usb-jtag") style = ResetStyle::UsbJtagSerial;
        else if (a == "--no-reset") style = ResetStyle::None;
        else if (a == "--baud") opt.baud = uint32_t(strtoul(next().c_str(), nullptr, 10));
        else if (a == "--no-verify") opt.verify = false;
        else if (a == "--verify-only") opt.write = false;
        else if (a == "--probe") probe = true;
        else if (a == "-v") verbose = true;
        else {
            usage();
            return 2;
        }
    }
    if (probe && !port.empty()) {
        PosixClock clock;
        OnePort ports(port, style);
        ConsoleObserver obs(verbose);
        JobResult r = runProbe(ports, clock, obs);
        if (!r.ok) {
            fprintf(stderr, "FAILED: %s\n", r.error.c_str());
            return 1;
        }
        fprintf(stderr, "OK: %s", r.chip->family);
        if (r.hasMac)
            fprintf(stderr, ", MAC %02x:%02x:%02x:%02x:%02x:%02x", r.mac[0], r.mac[1], r.mac[2], r.mac[3], r.mac[4],
                    r.mac[5]);
        fprintf(stderr, "\n");
        return 0;
    }
    if (port.empty() || (manifestPath.empty() == bins.empty())) {
        usage();
        return 2;
    }

    Manifest m;
    std::string dir;
    if (!manifestPath.empty()) {
        std::ifstream f(manifestPath);
        if (!f) {
            fprintf(stderr, "cannot read %s\n", manifestPath.c_str());
            return 1;
        }
        std::stringstream ss;
        ss << f.rdbuf();
        std::string json = ss.str(), err;
        if (!parseManifest(json.data(), json.size(), m, err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        size_t slash = manifestPath.rfind('/');
        dir = slash == std::string::npos ? "." : manifestPath.substr(0, slash);
    } else {
        ManifestBuild b;
        b.chipFamily = "*";
        for (const auto& spec : bins) {
            size_t at = spec.rfind('@');
            ManifestPart p;
            if (at == std::string::npos || !parseOffset(spec.substr(at + 1), p.offset)) {
                fprintf(stderr, "--bin wants file@offset, got %s\n", spec.c_str());
                return 2;
            }
            p.path = spec.substr(0, at);
            b.parts.push_back(p);
        }
        m.name = "command line";
        m.builds.push_back(b);
    }

    PosixClock clock;
    OnePort ports(port, style);
    DirSource files(dir);
    ConsoleObserver obs(verbose);
    JobResult r = runFlashJob(m, files, ports, clock, obs, opt);
    if (!r.ok) {
        fprintf(stderr, "FAILED: %s\n", r.error.c_str());
        return 1;
    }
    fprintf(stderr, "OK: %s, %u bytes in %.1f s\n", r.chip ? r.chip->family : "?", unsigned(r.bytesWritten),
            r.millis / 1000.0);
    return 0;
}
