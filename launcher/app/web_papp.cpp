// T48 + One ROM on P4 Launcher: the firmware's browser file manager (src/app/web.cpp), served by the app itself
// over the launcher's NET sockets while the burner runs. Same page (src/app/web_page.h) and the same /api calls:
// list, get, put (in 16 KB pieces, a zip unpacked into a folder), delete, mkdir, rename, use (make an image
// current), state (part, image, job), pace, and the One ROM names and notes. The firmware's Wi-Fi joining, setup
// hotspot and link watchdog are the launcher's business here and are left out.
//
// One thread accepts connections and answers them one at a time, each request with "Connection: close"; the
// page's calls are sequential. Port 80, or 8080 when the launcher's own file manager still holds 80.
#include "web_papp.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../../src/app/app.h"
#include "../../src/app/onerom.h"
#include "../../src/app/parts.h"
#include "../../src/app/runner.h"
#include "../../src/app/web_page.h"
#include "../../src/app/zipx.h"
#include "papp/papp.h"

namespace burner {
namespace webserv {
namespace {

// The browser sees paths under the card's root ("/burner/images/x.bin") and may only reach /burner and below.
constexpr const char *kCard = BURNER_SD;
constexpr const char *kTop = "/burner";
constexpr size_t kBuf = 16384;

const papp_if_net_t *g_net = nullptr;
papp_thread_t *g_thread = nullptr;
papp_mutex_t *g_mux = nullptr;
volatile bool g_stop = false;
volatile int g_port = 0;          // 0 until listening
std::string g_chosen;
uint32_t g_pace_ms = 0;            // pause per 16 KB received (see put)
char *g_buf = nullptr;

struct Req {
  papp_sock_t *s;
  std::string method, path, query;
  long content_len = 0;
  std::string pending;             // body bytes that came in with the headers
};

// ---- sending ------------------------------------------------------------------

bool sendAll(papp_sock_t *s, const void *p, size_t n) {
  const char *c = (const char *)p;
  while (n) {
    const int w = g_net->send(s, c, n, 15000);
    if (w <= 0) return false;
    c += w;
    n -= (size_t)w;
  }
  return true;
}

bool head(Req &r, const char *status, const char *type, long len) {
  char h[256];
  int n = snprintf(h, sizeof(h), "HTTP/1.1 %s\r\nContent-Type: %s\r\nCache-Control: no-store\r\nConnection: close\r\n",
                   status, type);
  if (len >= 0) n += snprintf(h + n, sizeof(h) - n, "Content-Length: %ld\r\n", len);
  n += snprintf(h + n, sizeof(h) - n, "\r\n");
  return sendAll(r.s, h, n);
}

void reply(Req &r, const char *status, const char *type, const std::string &body) {
  if (head(r, status, type, (long)body.size())) sendAll(r.s, body.data(), body.size());
}
void fail(Req &r, const char *status, const char *why) { reply(r, status, "text/plain", why); }
void ok(Req &r) { reply(r, "200 OK", "text/plain", "ok"); }

// ---- request bits ----------------------------------------------------------------

std::string query(const Req &r, const char *key) {
  const std::string k = std::string(key) + "=";
  size_t at = 0;
  while (at <= r.query.size()) {
    const size_t end = std::min(r.query.find('&', at), r.query.size());
    if (r.query.compare(at, k.size(), k) == 0) {
      std::string out;
      for (size_t i = at + k.size(); i < end; i++) {
        const char c = r.query[i];
        if (c == '%' && i + 2 < end && isxdigit((unsigned char)r.query[i + 1]) &&
            isxdigit((unsigned char)r.query[i + 2])) {
          const char hx[3] = {r.query[i + 1], r.query[i + 2], 0};
          out += (char)strtol(hx, nullptr, 16);
          i += 2;
        } else {
          out += c == '+' ? ' ' : c;
        }
      }
      return out;
    }
    at = end + 1;
  }
  return "";
}

// Up to n body bytes: what came with the headers first, then the socket. 0 = the sender closed, < 0 = error.
int body(Req &r, char *out, size_t n) {
  if (!r.pending.empty()) {
    const size_t k = std::min(n, r.pending.size());
    memcpy(out, r.pending.data(), k);
    r.pending.erase(0, k);
    return (int)k;
  }
  return g_net->recv(r.s, out, n, 15000);
}

// The card path for a browser path, or "" if it is outside /burner.
std::string cardPath(const std::string &p) {
  if (p.compare(0, strlen(kTop), kTop) != 0) return "";
  if (p.size() > strlen(kTop) && p[strlen(kTop)] != '/') return "";
  if (p.find("..") != std::string::npos) return "";
  return std::string(kCard) + p;
}

std::string jsonStr(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if ((unsigned char)c < 0x20) continue;
    o += c;
  }
  return o + "\"";
}

std::string jsonText(const std::string &v) {
  std::string o = "\"";
  for (char c : v) {
    if (c == '"' || c == '\\') o += '\\', o += c;
    else if (c == '\n') o += "\\n";
    else if ((unsigned char)c >= 0x20) o += c;
  }
  return o + "\"";
}

// ---- the calls -----------------------------------------------------------------------

void page(Req &r) {
  if (head(r, "200 OK", "text/html", (long)sizeof(kWebPage) - 1)) sendAll(r.s, kWebPage, sizeof(kWebPage) - 1);
}

void state(Req &r) {
  const auto st = runner::status();
  const int p = app::part();
  const std::string j = "{\"part\":" + jsonStr(p >= 0 ? parts::row(p).name : "") +
                        ",\"image\":" + jsonStr(app::image().path) + ",\"t48\":" + (app::status().t48 ? "true" : "false") +
                        ",\"busy\":" + (st.busy ? "true" : "false") + ",\"job\":" + jsonStr(st.title) + "}";
  reply(r, "200 OK", "application/json", j);
}

void oneromList(Req &r) {
  std::string j = "{\"connected\":" + jsonText(onerom::serial()) + ",\"devices\":[";
  bool first = true;
  for (const auto &d : onerom::known()) {
    const auto &n = d.second;
    j += std::string(first ? "" : ",") + "{\"serial\":" + jsonText(d.first) + ",\"name\":" + jsonText(n.name) +
         ",\"notes\":" + jsonText(n.notes) + ",\"seen\":" + jsonText(n.seen) + ",\"programmed\":" +
         jsonText(n.programmed) + ",\"image\":" + jsonText(n.image) + ",\"type\":" + jsonText(n.type) +
         ",\"firmware\":" + jsonText(n.firmware) + ",\"board\":" + jsonText(onerom::boardLabel(n.board)) + "}";
    first = false;
  }
  j += "]}";
  reply(r, "200 OK", "application/json", j);
}

// POST /api/onerom?serial=X, body: the name on the first line, the notes after.
void oneromSave(Req &r) {
  const std::string serial = query(r, "serial");
  bool hex = !serial.empty() && serial.size() <= 32;
  for (char c : serial) hex = hex && isxdigit((unsigned char)c);
  if (!hex) return fail(r, "400 Bad Request", "bad serial");
  if (r.content_len > 4096) return fail(r, "413 Payload Too Large", "notes are limited to 4 KB");
  std::string b((size_t)r.content_len, '\0');
  size_t got = 0;
  while (got < b.size()) {
    const int n = body(r, &b[got], b.size() - got);
    if (n <= 0) return fail(r, "500 Internal Server Error", "upload interrupted");
    got += (size_t)n;
  }
  b.erase(std::remove(b.begin(), b.end(), '\r'), b.end());
  const size_t nl = b.find('\n');
  onerom::Notes n;
  onerom::loadNotes(serial, &n);
  n.name = b.substr(0, nl);
  n.notes = nl == std::string::npos ? "" : b.substr(nl + 1);
  if (!onerom::saveNotes(serial, n)) return fail(r, "500 Internal Server Error", "could not save");
  ok(r);
}

void list(Req &r) {
  const std::string path = cardPath(query(r, "path"));
  if (path.empty()) return fail(r, "403 Forbidden", "outside /burner");
  mkdir((std::string(kCard) + kTop).c_str(), 0777);
  mkdir(app::kImages, 0777);
  DIR *d = opendir(path.c_str());
  if (!d) return fail(r, "404 Not Found", "no such folder");
  std::string j = "[";
  bool first = true;
  while (dirent *e = readdir(d)) {
    if (e->d_name[0] == '.') continue;
    struct stat st;
    if (stat((path + "/" + e->d_name).c_str(), &st) != 0) continue;
    char b[64];
    snprintf(b, sizeof(b), ",\"dir\":%s,\"size\":%ld}", S_ISDIR(st.st_mode) ? "true" : "false", (long)st.st_size);
    j += std::string(first ? "" : ",") + "{\"name\":" + jsonStr(e->d_name) + b;
    first = false;
  }
  closedir(d);
  reply(r, "200 OK", "application/json", j + "]");
}

void get(Req &r) {
  const std::string path = cardPath(query(r, "path"));
  if (path.empty()) return fail(r, "403 Forbidden", "outside /burner");
  struct stat st;
  FILE *f = stat(path.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) ? fopen(path.c_str(), "rb") : nullptr;
  if (!f) return fail(r, "404 Not Found", "no such file");
  // ?view=1: shown in the browser (README files), not downloaded.
  if (head(r, "200 OK", query(r, "view") == "1" ? "text/plain; charset=utf-8" : "application/octet-stream",
           (long)st.st_size)) {
    size_t n;
    while ((n = fread(g_buf, 1, kBuf, f)) > 0)
      if (!sendAll(r.s, g_buf, n)) break;
  }
  fclose(f);
}

// The body is the file itself (no multipart), streamed straight to the card. The page sends a file in 16 KB
// pieces (?offset=&total=): one long inbound stream is what wedges the C6's SDIO link (espressif/esp-hosted-mcu
// #184). Each piece appends to the .part file; the last one finishes it. Without the two parameters the body is
// the whole file.
void put(Req &r) {
  const std::string path = cardPath(query(r, "path"));
  if (path.empty()) return fail(r, "403 Forbidden", "outside /burner");
  const std::string tmp = path + ".part";
  const std::string off_s = query(r, "offset"), total_s = query(r, "total");
  const bool pieces = !off_s.empty() && !total_s.empty();
  const long offset = pieces ? atol(off_s.c_str()) : 0;
  const long total = pieces ? atol(total_s.c_str()) : r.content_len;
  if (pieces && offset > 0) {
    struct stat st;
    if (stat(tmp.c_str(), &st) != 0 || st.st_size != offset)
      return fail(r, "409 Conflict", "upload out of step; start it again");
  }
  FILE *f = fopen(tmp.c_str(), offset > 0 ? "ab" : "wb");
  if (!f) return fail(r, "500 Internal Server Error", "cannot create the file");
  long left = r.content_len;
  while (left > 0) {
    const int n = body(r, g_buf, left < (long)kBuf ? (size_t)left : kBuf);
    if (n <= 0 || fwrite(g_buf, 1, (size_t)n, f) != (size_t)n) {
      fclose(f);
      remove(tmp.c_str());
      return fail(r, "500 Internal Server Error", "upload interrupted");
    }
    left -= n;
    if (g_pace_ms) papp_delay_ms(g_pace_ms);
  }
  fclose(f);
  if (offset + r.content_len < total) return ok(r);   // more pieces to come
  remove(path.c_str());
  if (rename(tmp.c_str(), path.c_str()) != 0) return fail(r, "500 Internal Server Error", "rename failed");
  runner::note("Wi-Fi: received %s (%ld bytes)", app::baseName(path).c_str(), total);
  // A zip is a way of carrying files, not an image: unpack it into a folder named after it, and drop the zip
  // once everything is out.
  if (zipx::isZip(path)) {
    const std::string dest = path.substr(0, path.rfind('/') + 1) + zipx::stem(app::baseName(path));
    const auto z = zipx::extract(path, dest);
    char msg[200];
    if (z.ok) {
      remove(path.c_str());
      snprintf(msg, sizeof(msg), "Extracted %d files into %s/", z.files, app::baseName(dest).c_str());
    } else {
      snprintf(msg, sizeof(msg), "Uploaded, but extracting failed: %s", z.error.c_str());
    }
    runner::note("Wi-Fi: %s", msg);
    return reply(r, "200 OK", "text/plain", msg);
  }
  ok(r);
}

void del(Req &r) {
  const std::string path = cardPath(query(r, "path"));
  if (path.empty() || path == std::string(kCard) + kTop) return fail(r, "403 Forbidden", "not allowed");
  struct stat st;
  if (stat(path.c_str(), &st) != 0) return fail(r, "404 Not Found", "no such file");
  const int k = S_ISDIR(st.st_mode) ? rmdir(path.c_str()) : remove(path.c_str());
  if (k != 0) return fail(r, "409 Conflict", S_ISDIR(st.st_mode) ? "folder is not empty" : "delete failed");
  ok(r);
}

void mkd(Req &r) {
  const std::string path = cardPath(query(r, "path"));
  if (path.empty()) return fail(r, "403 Forbidden", "outside /burner");
  if (mkdir(path.c_str(), 0777) != 0) return fail(r, "409 Conflict", "could not make the folder");
  ok(r);
}

void ren(Req &r) {
  const std::string from = cardPath(query(r, "from")), to = cardPath(query(r, "to"));
  if (from.empty() || to.empty()) return fail(r, "403 Forbidden", "outside /burner");
  if (rename(from.c_str(), to.c_str()) != 0) return fail(r, "409 Conflict", "rename failed");
  ok(r);
}

void pace(Req &r) {
  g_pace_ms = (uint32_t)atoi(query(r, "ms").c_str());
  ok(r);
}

void use(Req &r) {
  const std::string path = cardPath(query(r, "path"));
  if (path.empty()) return fail(r, "403 Forbidden", "outside /burner");
  if (runner::busy()) return fail(r, "409 Conflict", "the programmer is busy");
  papp_mutex_lock(g_mux);
  g_chosen = path;
  papp_mutex_unlock(g_mux);
  ok(r);
}

// Drains what is left of a request body nobody read, so the reply is not cut off by a reset.
void drain(Req &r) {
  long left = r.content_len - (long)r.pending.size();
  r.pending.clear();
  while (left > 0) {
    const int n = g_net->recv(r.s, g_buf, left < (long)kBuf ? (size_t)left : kBuf, 2000);
    if (n <= 0) break;
    left -= n;
  }
}

void serve(papp_sock_t *s) {
  // The request line and headers: up to 4 KB.
  std::string h;
  size_t end = std::string::npos;
  while (h.size() < 4096) {
    const int n = g_net->recv(s, g_buf, 1024, 10000);
    if (n <= 0) return;
    h.append(g_buf, (size_t)n);
    if ((end = h.find("\r\n\r\n")) != std::string::npos) break;
  }
  if (end == std::string::npos) return;
  Req r;
  r.s = s;
  r.pending = h.substr(end + 4);
  const size_t sp1 = h.find(' '), sp2 = h.find(' ', sp1 + 1);
  if (sp1 == std::string::npos || sp2 == std::string::npos) return;
  r.method = h.substr(0, sp1);
  std::string uri = h.substr(sp1 + 1, sp2 - sp1 - 1);
  const size_t q = uri.find('?');
  r.path = uri.substr(0, q);
  r.query = q == std::string::npos ? "" : uri.substr(q + 1);
  for (size_t at = h.find("\r\n"); at < end; at = h.find("\r\n", at + 2)) {
    std::string line = h.substr(at + 2, h.find("\r\n", at + 2) - at - 2);
    std::string name = line.substr(0, line.find(':'));
    std::transform(name.begin(), name.end(), name.begin(), ::tolower);
    if (name == "content-length") r.content_len = atol(line.c_str() + line.find(':') + 1);
  }

  const std::string &m = r.method, &p = r.path;
  if (m == "GET" && (p == "/" || p == "/index.html")) page(r);
  else if (m == "GET" && p == "/api/state") state(r);
  else if (m == "GET" && p == "/api/list") list(r);
  else if (m == "GET" && p == "/api/get") get(r);
  else if (m == "PUT" && p == "/api/put") put(r);
  else if (m == "POST" && p == "/api/delete") del(r);
  else if (m == "POST" && p == "/api/mkdir") mkd(r);
  else if (m == "POST" && p == "/api/rename") ren(r);
  else if (m == "POST" && p == "/api/use") use(r);
  else if (m == "POST" && p == "/api/pace") pace(r);
  else if (m == "GET" && p == "/api/onerom") oneromList(r);
  else if (m == "POST" && p == "/api/onerom") oneromSave(r);
  else fail(r, "404 Not Found", "no such page");
  if (m != "PUT" && !(m == "POST" && p == "/api/onerom")) drain(r);
}

papp_sock_t *listenOn(uint16_t port) {
  int err = 0;
  papp_sock_t *s = g_net->socket(PAPP_SOCK_TCP, &err);
  if (!s) return nullptr;
  g_net->set_opt(s, PAPP_SO_REUSEADDR, 1);
  if (g_net->bind(s, port) < 0 || g_net->listen(s, 4) < 0) {
    g_net->close(s);
    return nullptr;
  }
  return s;
}

int run(void *) {
  // Wait for the network: the launcher joins its saved one (up() returns at once when already on).
  while (!g_stop) {
    const int k = g_net->up(5000);
    if (k == PAPP_E_EXIT) return 0;
    if (k == PAPP_E_OK) break;
    for (int i = 0; i < 50 && !g_stop; i++) papp_delay_ms(100);
  }
  papp_sock_t *ls = nullptr;
  uint16_t port = 80;
  while (!g_stop && !ls) {
    if ((ls = listenOn(80))) port = 80;
    else if ((ls = listenOn(8080))) port = 8080;
    else papp_delay_ms(2000);
  }
  if (!ls) return 0;
  g_port = port;
  papp_log("T48: file manager on port %u\n", (unsigned)port);
  while (!g_stop) {
    int err = 0;
    papp_sock_t *c = g_net->accept(ls, nullptr, 500, &err);
    if (!c) {
      if (err == PAPP_E_EXIT) break;
      continue;
    }
    g_net->set_opt(c, PAPP_SO_NODELAY, 1);
    serve(c);
    g_net->close(c);
  }
  g_net->close(ls);
  g_port = 0;
  return 0;
}

}  // namespace

void begin() {
  g_net = papp_net();
  if (!g_net) return;
  g_mux = papp_mutex_create(false);
  g_buf = (char *)malloc(kBuf);
  if (!g_mux || !g_buf) return;
  papp_thread_cfg_t cfg = {};
  cfg.name = "t48_web";
  cfg.stack_size = 16384;   // internal RAM: the thread writes the card
  cfg.prio = PAPP_PRIO_LOW;
  cfg.core = -1;
  g_thread = papp_thread_create(run, nullptr, &cfg);
}

void end() {
  if (!g_thread) return;
  g_stop = true;
  papp_thread_join(g_thread, 5000, nullptr);
  g_thread = nullptr;
}

int port() { return g_port; }

bool takeChosenImage(std::string *path) {
  if (!g_mux) return false;
  papp_mutex_lock(g_mux);
  const bool have = !g_chosen.empty();
  if (have) {
    *path = g_chosen;
    g_chosen.clear();
  }
  papp_mutex_unlock(g_mux);
  return have;
}

}  // namespace webserv
}  // namespace burner
