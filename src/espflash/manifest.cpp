#include "manifest.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace espflash {

bool parseOffset(const std::string& raw, uint32_t& out) {
    std::string s;
    for (char c : raw)
        if (!std::isspace(static_cast<unsigned char>(c)) && c != '_') s.push_back(c);
    if (s.empty()) return false;
    uint64_t mult = 1;
    char last = char(std::toupper(static_cast<unsigned char>(s.back())));
    if (last == 'K' || last == 'M') {
        // Don't mistake a hex digit for a suffix: "0x1000" has no suffix, "0x1K" is odd but ok.
        mult = last == 'K' ? 1024 : 1024 * 1024;
        s.pop_back();
        if (s.empty()) return false;
    }
    char* end = nullptr;
    int base = 10;
    const char* p = s.c_str();
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        p += 2;
    }
    if (*p == '\0') return false;
    unsigned long long v = strtoull(p, &end, base);
    if (!end || *end != '\0') return false;
    v *= mult;
    if (v > 0xFFFFFFFFULL) return false;
    out = uint32_t(v);
    return true;
}

const ManifestBuild* Manifest::buildFor(ChipId chip) const {
    for (const auto& b : builds) {
        const ChipInfo* c = chipByFamily(b.chipFamily.c_str());
        if (c && c->id == chip) return &b;
    }
    // "*" (our extension, used for single-.bin uploads) matches any chip; the
    // image header check in the flash job still guards against mismatches.
    for (const auto& b : builds)
        if (b.chipFamily == "*") return &b;
    return nullptr;
}

std::string Manifest::families() const {
    std::string s;
    for (const auto& b : builds) {
        if (!s.empty()) s += ", ";
        s += b.chipFamily;
    }
    return s;
}

// ---------------------------------------------------------------- JSON
// A reader for just what a manifest needs (objects, arrays, strings, numbers, true/false/null), so the
// library stands on the C++ library alone.
namespace {

struct Json {
    enum Kind : uint8_t { Null, Bool, Number, String, Array, Object } kind = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> members;

    const Json* get(const char* key) const {
        if (kind != Object) return nullptr;
        for (const auto& m : members)
            if (m.first == key) return &m.second;
        return nullptr;
    }
    std::string text(const char* key) const {
        const Json* v = get(key);
        return v && v->kind == String ? v->str : std::string();
    }
};

class JsonReader {
public:
    JsonReader(const char* s, size_t len) : p_(s), end_(s + len) {}

    bool parse(Json& out, std::string& error) {
        if (!value(out, 0)) {
            error = error_.empty() ? "bad JSON" : error_;
            return false;
        }
        space();
        if (p_ != end_) {
            error = "text after the end of the JSON";
            return false;
        }
        return true;
    }

private:
    const char* p_;
    const char* end_;
    std::string error_;

    bool fail(const char* why) {
        if (error_.empty()) error_ = why;
        return false;
    }
    void space() {
        while (p_ < end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\n' || *p_ == '\r')) ++p_;
    }
    bool word(const char* w) {
        size_t n = strlen(w);
        if (size_t(end_ - p_) < n || memcmp(p_, w, n) != 0) return false;
        p_ += n;
        return true;
    }
    static void utf8(std::string& s, uint32_t c) {
        if (c < 0x80) {
            s.push_back(char(c));
        } else if (c < 0x800) {
            s.push_back(char(0xC0 | (c >> 6)));
            s.push_back(char(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            s.push_back(char(0xE0 | (c >> 12)));
            s.push_back(char(0x80 | ((c >> 6) & 0x3F)));
            s.push_back(char(0x80 | (c & 0x3F)));
        } else {
            s.push_back(char(0xF0 | (c >> 18)));
            s.push_back(char(0x80 | ((c >> 12) & 0x3F)));
            s.push_back(char(0x80 | ((c >> 6) & 0x3F)));
            s.push_back(char(0x80 | (c & 0x3F)));
        }
    }
    bool hex4(uint32_t& v) {
        if (end_ - p_ < 4) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = *p_++;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') v |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= uint32_t(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& out) {
        if (p_ >= end_ || *p_ != '"') return fail("a string was expected");
        ++p_;
        out.clear();
        while (p_ < end_) {
            char c = *p_++;
            if (c == '"') return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (p_ >= end_) break;
            char e = *p_++;
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u': {
                    uint32_t c1 = 0, c2 = 0;
                    if (!hex4(c1)) return fail("bad \\u escape");
                    if (c1 >= 0xD800 && c1 < 0xDC00 && end_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
                        p_ += 2;
                        if (!hex4(c2)) return fail("bad \\u escape");
                        c1 = 0x10000 + ((c1 - 0xD800) << 10) + (c2 - 0xDC00);
                    }
                    utf8(out, c1);
                    break;
                }
                default: out.push_back(e);  // \" \\ \/
            }
        }
        return fail("a string does not end");
    }
    bool value(Json& out, int depth) {
        if (depth > 16) return fail("nested too deep");
        space();
        if (p_ >= end_) return fail("the JSON ends early");
        char c = *p_;
        if (c == '{') {
            ++p_;
            out.kind = Json::Object;
            space();
            if (p_ < end_ && *p_ == '}') {
                ++p_;
                return true;
            }
            for (;;) {
                space();
                std::string key;
                if (!string(key)) return false;
                space();
                if (p_ >= end_ || *p_ != ':') return fail("a ':' was expected");
                ++p_;
                Json v;
                if (!value(v, depth + 1)) return false;
                out.members.emplace_back(std::move(key), std::move(v));
                space();
                if (p_ < end_ && *p_ == ',') {
                    ++p_;
                    continue;
                }
                if (p_ < end_ && *p_ == '}') {
                    ++p_;
                    return true;
                }
                return fail("a ',' or '}' was expected");
            }
        }
        if (c == '[') {
            ++p_;
            out.kind = Json::Array;
            space();
            if (p_ < end_ && *p_ == ']') {
                ++p_;
                return true;
            }
            for (;;) {
                Json v;
                if (!value(v, depth + 1)) return false;
                out.items.push_back(std::move(v));
                space();
                if (p_ < end_ && *p_ == ',') {
                    ++p_;
                    continue;
                }
                if (p_ < end_ && *p_ == ']') {
                    ++p_;
                    return true;
                }
                return fail("a ',' or ']' was expected");
            }
        }
        if (c == '"') {
            out.kind = Json::String;
            return string(out.str);
        }
        if (word("true")) {
            out.kind = Json::Bool;
            out.b = true;
            return true;
        }
        if (word("false")) {
            out.kind = Json::Bool;
            return true;
        }
        if (word("null")) return true;
        if (c == '-' || (c >= '0' && c <= '9')) {
            std::string n;
            while (p_ < end_ && (*p_ == '-' || *p_ == '+' || *p_ == '.' || *p_ == 'e' || *p_ == 'E' ||
                                 (*p_ >= '0' && *p_ <= '9')))
                n.push_back(*p_++);
            char* e = nullptr;
            out.num = strtod(n.c_str(), &e);
            if (!e || *e) return fail("bad number");
            out.kind = Json::Number;
            return true;
        }
        return fail("unexpected character");
    }
};

std::string quoted(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            o.push_back('\\');
            o.push_back(char(c));
        } else if (c < 0x20) {
            char b[8];
            snprintf(b, sizeof(b), "\\u%04x", c);
            o += b;
        } else {
            o.push_back(char(c));
        }
    }
    return o + "\"";
}

}  // namespace

bool parseManifest(const char* json, size_t len, Manifest& out, std::string& error) {
    Json doc;
    std::string why;
    if (!JsonReader(json, len).parse(doc, why) || doc.kind != Json::Object) {
        error = "manifest JSON: " + (why.empty() ? std::string("not an object") : why);
        return false;
    }
    out = Manifest();
    out.name = doc.text("name");
    out.version = doc.text("version");
    if (const Json* v = doc.get("version"))
        if (v->kind == Json::Number) {
            char b[32];
            snprintf(b, sizeof(b), "%g", v->num);
            out.version = b;
        }
    if (const Json* e = doc.get("new_install_prompt_erase")) out.eraseOnInstall = e->kind == Json::Bool && e->b;

    const Json* builds = doc.get("builds");
    if (!builds || builds->kind != Json::Array || builds->items.empty()) {
        error = "manifest has no \"builds\"";
        return false;
    }
    for (const Json& b : builds->items) {
        ManifestBuild build;
        build.chipFamily = b.text("chipFamily");
        if (build.chipFamily.empty()) {
            error = "a build is missing \"chipFamily\"";
            return false;
        }
        const Json* parts = b.get("parts");
        if (!parts || parts->kind != Json::Array || parts->items.empty()) {
            error = "build " + build.chipFamily + " has no parts";
            return false;
        }
        for (const Json& p : parts->items) {
            ManifestPart part;
            part.path = p.text("path");
            if (part.path.empty()) {
                error = "a part in build " + build.chipFamily + " has no path";
                return false;
            }
            const Json* off = p.get("offset");
            if (off && off->kind == Json::Number && off->num >= 0 && off->num <= 4294967295.0 &&
                off->num == double(uint32_t(off->num))) {
                part.offset = uint32_t(off->num);
            } else if (off && off->kind == Json::String) {
                if (!parseOffset(off->str, part.offset)) {
                    error = "bad offset for " + part.path;
                    return false;
                }
            } else {
                error = "missing offset for " + part.path;
                return false;
            }
            build.parts.push_back(part);
        }
        out.builds.push_back(build);
    }
    return true;
}

std::string manifestToJson(const Manifest& m) {
    std::string s = "{\n  \"name\": " + quoted(m.name);
    if (!m.version.empty()) s += ",\n  \"version\": " + quoted(m.version);
    if (m.eraseOnInstall) s += ",\n  \"new_install_prompt_erase\": true";
    s += ",\n  \"builds\": [";
    for (size_t i = 0; i < m.builds.size(); ++i) {
        const auto& b = m.builds[i];
        s += std::string(i ? "," : "") + "\n    {\n      \"chipFamily\": " + quoted(b.chipFamily) + ",\n      \"parts\": [";
        for (size_t j = 0; j < b.parts.size(); ++j) {
            s += std::string(j ? "," : "") + "\n        { \"path\": " + quoted(b.parts[j].path) +
                 ", \"offset\": " + std::to_string(b.parts[j].offset) + " }";
        }
        s += "\n      ]\n    }";
    }
    s += "\n  ]\n}\n";
    return s;
}

}  // namespace espflash
