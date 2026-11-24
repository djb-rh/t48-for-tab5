#include "flash_job.h"

#include <cstdarg>
#include <cstdio>
#include <vector>

#include "md5.h"

namespace espflash {

const char* stageName(Stage s) {
    switch (s) {
        case Stage::Idle: return "idle";
        case Stage::Connecting: return "connecting";
        case Stage::Detecting: return "detecting chip";
        case Stage::Preparing: return "preparing";
        case Stage::Erasing: return "erasing";
        case Stage::Writing: return "writing";
        case Stage::Verifying: return "verifying";
        case Stage::Resetting: return "resetting";
        case Stage::Done: return "done";
        case Stage::Failed: return "failed";
    }
    return "?";
}

bool imageMatchesChip(const uint8_t* hdr, size_t len, const ChipInfo& chip, std::string& why) {
    // esp_image_header_t: magic 0xE9 at [0], extended header chip_id (u16) at [12].
    if (len < 24 || hdr[0] != 0xE9) return true;
    if (chip.id == ChipId::Esp8266) return true;  // no extended header
    uint16_t id = uint16_t(hdr[12] | (hdr[13] << 8));
    if (id == chip.imageChipId) return true;
    char buf[96];
    snprintf(buf, sizeof(buf), "image is built for chip id %u, target is %s (id %u)", unsigned(id), chip.family,
             unsigned(chip.imageChipId));
    why = buf;
    return false;
}

namespace {

struct LoaderTrace {
    JobObserver* obs;
    static void fn(const char* line, void* ctx) { static_cast<LoaderTrace*>(ctx)->obs->onLog(line); }
};

class Job {
public:
    Job(const Manifest& m, FileSource& f, PortProvider& p, Clock& c, JobObserver& o, const JobOptions& opt)
        : m_(m), files_(f), ports_(p), clock_(c), obs_(o), opt_(opt) {}

    JobResult run(bool probeOnly = false) {
        uint32_t t0 = clock_.millis();
        bool ok = probeOnly ? probeInner() : runInner();
        res_.ok = ok;
        res_.millis = clock_.millis() - t0;
        if (ok) {
            stage(Stage::Done, nullptr);
        } else {
            stage(Stage::Failed, res_.error.c_str());
        }
        return res_;
    }

private:
    bool failed(const std::string& msg) {
        res_.error = msg;
        return false;
    }

    void stage(Stage s, const char* detail) { obs_.onStage(s, detail ? detail : ""); }

    void log(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        char buf[160];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        obs_.onLog(buf);
    }

    bool connect(std::unique_ptr<RomLoader>& loader) {
        stage(Stage::Connecting, nullptr);
        SerialPort* port = ports_.acquire(3000);
        if (!port) return failed("no target connected");
        loader.reset(new RomLoader(*port, clock_));
        loader->setTrace(&LoaderTrace::fn, &trace_);
        if (loader->connect()) return true;

        // USB-Serial/JTAG targets re-enumerate when reset; once they're back
        // they are already in download mode, so just sync with the new port.
        if (loader->lastError().find("disconnected") != std::string::npos) {
            log("target dropped off USB during reset, waiting for it to return");
            port = ports_.acquire(5000);
            if (!port) return failed("target did not come back after reset");
            // Resetting it again would only send it away again: first see whether it answers as it is.
            loader.reset(new RomLoader(*port, clock_));
            loader->setTrace(&LoaderTrace::fn, &trace_);
            if (loader->connect(2, false)) return true;
            if (loader->lastError().find("disconnected") == std::string::npos && loader->connect(3)) return true;
        }
        return failed(loader->lastError());
    }

    bool probeInner() {
        trace_.obs = &obs_;
        std::unique_ptr<RomLoader> loader;
        if (!connect(loader)) return false;
        RomLoader& L = *loader;
        stage(Stage::Detecting, nullptr);
        if (!L.detectChip()) return failed(L.lastError());
        res_.chip = L.chip();
        log("detected %s", res_.chip->family);
        if (L.prepareTarget() && L.readMac(res_.mac)) res_.hasMac = true;
        if (opt_.resetAfter) {
            stage(Stage::Resetting, nullptr);
            L.hardReset();
        }
        return true;
    }

    bool runInner() {
        trace_.obs = &obs_;
        std::unique_ptr<RomLoader> loader;
        if (!connect(loader)) return false;
        RomLoader& L = *loader;

        stage(Stage::Detecting, nullptr);
        if (!L.detectChip()) return failed(L.lastError());
        const ChipInfo* chip = L.chip();
        res_.chip = chip;
        log("detected %s", chip->family);
        if (!chip->supported) return failed(std::string(chip->family) + " is not supported yet");

        const ManifestBuild* build = m_.buildFor(chip->id);
        if (!build) {
            return failed(std::string("no build for ") + chip->family + " in this package (has: " + m_.families() +
                          ")");
        }

        // Open everything before touching the target's flash.
        struct Open {
            const ManifestPart* part;
            std::unique_ptr<FileReader> reader;
            uint32_t size;
        };
        std::vector<Open> parts;
        uint32_t total = 0;
        for (const auto& p : build->parts) {
            auto r = files_.open(p.path);
            if (!r) return failed("cannot open " + p.path);
            uint32_t sz = r->size();
            if (sz == 0) return failed(p.path + " is empty");
            if (p.offset % FLASH_SECTOR_SIZE != 0) {
                char buf[48];
                snprintf(buf, sizeof(buf), ": offset 0x%x is not 4 KB aligned", unsigned(p.offset));
                return failed(p.path + buf);
            }
            if (uint64_t(p.offset) + sz > opt_.flashSize) return failed(p.path + " does not fit in flash");
            total += sz;
            parts.push_back({&p, std::move(r), sz});
        }
        // Overlap check.
        for (size_t i = 0; i < parts.size(); ++i)
            for (size_t j = i + 1; j < parts.size(); ++j) {
                uint32_t a0 = parts[i].part->offset, a1 = a0 + parts[i].size;
                uint32_t b0 = parts[j].part->offset, b1 = b0 + parts[j].size;
                if (a0 < b1 && b0 < a1)
                    return failed(parts[i].part->path + " overlaps " + parts[j].part->path);
            }

        stage(Stage::Preparing, chip->family);
        if (!L.prepareTarget()) return failed(L.lastError());
        if (!L.spiAttach()) return failed(L.lastError());
        if (!L.setFlashParams(opt_.flashSize)) return failed(L.lastError());

        SerialPort* port = ports_.acquire(0);
        if (opt_.baud > ROM_BAUD && port && port->baudMatters()) {
            log("switching to %u baud", unsigned(opt_.baud));
            if (!L.changeBaud(opt_.baud)) return failed(L.lastError());
        }

        std::vector<uint8_t> buf(FLASH_WRITE_SIZE);
        uint32_t done = 0;
        obs_.onProgress(0, total);
        std::vector<std::string> digests;
        for (auto& op : parts) {
            const ManifestPart& p = *op.part;
            char detail[96];
            snprintf(detail, sizeof(detail), "%s @ 0x%x", p.path.c_str(), unsigned(p.offset));
            if (opt_.write) {
                stage(Stage::Erasing, detail);
                if (!L.flashBegin(op.size, p.offset)) return failed(L.lastError());
            }

            stage(opt_.write ? Stage::Writing : Stage::Verifying, detail);
            Md5 md5;
            uint32_t seq = 0, left = op.size;
            bool first = true;
            while (left > 0) {
                size_t want = left < FLASH_WRITE_SIZE ? left : FLASH_WRITE_SIZE;
                size_t got = 0;
                while (got < want) {
                    int n = op.reader->read(buf.data() + got, want - got);
                    if (n <= 0) return failed("read error in " + p.path);
                    got += size_t(n);
                }
                if (first) {
                    first = false;
                    std::string why;
                    if (opt_.checkImageChip && !imageMatchesChip(buf.data(), got, *chip, why))
                        return failed(p.path + ": " + why);
                }
                md5.update(buf.data(), got);
                if (opt_.write && !L.flashBlock(buf.data(), got, seq++)) return failed(L.lastError());
                left -= uint32_t(got);
                done += uint32_t(got);
                obs_.onProgress(done, total);
            }
            digests.push_back(md5.hex());
            if (opt_.write) res_.bytesWritten += op.size;
        }

        if (opt_.verify || !opt_.write) {
            stage(Stage::Verifying, nullptr);
            for (size_t i = 0; i < parts.size(); ++i) {
                std::string remote;
                if (!L.flashMd5(parts[i].part->offset, parts[i].size, remote)) return failed(L.lastError());
                if (remote != digests[i]) {
                    return failed((opt_.write ? "verify failed for " : "the flash does not hold ") + parts[i].part->path +
                                  " (flash " + remote + ", file " + digests[i] + ")");
                }
                log("verified %s (md5 %s)", parts[i].part->path.c_str(), remote.c_str());
            }
        }

        if (opt_.resetAfter) {
            stage(Stage::Resetting, nullptr);
            L.hardReset();
        }
        return true;
    }

    const Manifest m_;
    FileSource& files_;
    PortProvider& ports_;
    Clock& clock_;
    JobObserver& obs_;
    JobOptions opt_;
    JobResult res_;
    LoaderTrace trace_{nullptr};
};

}  // namespace

JobResult runFlashJob(const Manifest& manifest, FileSource& files, PortProvider& ports, Clock& clock,
                      JobObserver& obs, const JobOptions& opt) {
    Job job(manifest, files, ports, clock, obs, opt);
    return job.run();
}

JobResult runProbe(PortProvider& ports, Clock& clock, JobObserver& obs, bool resetAfter) {
    struct NoFiles : FileSource {
        std::unique_ptr<FileReader> open(const std::string&) override { return nullptr; }
    } files;
    JobOptions opt;
    opt.resetAfter = resetAfter;
    Job job(Manifest(), files, ports, clock, obs, opt);
    return job.run(true);
}

}  // namespace espflash
