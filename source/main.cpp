// SSBot — Nintendo Switch Screenshot Bot
// Modern SDL2 UI + WiFi web config server + multi-chat support
//
// Web config: open http://<switch-ip>:7777 on any device in same WiFi,
//             log in with the PIN shown on the Switch screen (any username).
// Controls:  A=Send  Y=Preview  B=Refresh  MINUS=About  PLUS=Exit
//            D-Pad=Navigate

#include <switch.h>
#include <SDL.h>
#include <SDL_image.h>
#include <SDL2/SDL2_gfxPrimitives.h>
#include <curl/curl.h>

#if LIBCURL_VERSION_NUM < 0x073800
#error "libcurl >= 7.56.0 required (curl_mime API)"
#endif

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>

#include <atomic>
#include <string>
#include <vector>
#include <utility>
#include <algorithm>

// ─── Constants ────────────────────────────────────────────────────────────────

static const char *CONFIG_DIR      = "sdmc:/switch/ssbot/";
static const char *CONFIG_PATH     = "sdmc:/switch/ssbot/config.txt";
static const char *CONFIG_PATH_OLD = "sdmc:/switch/telegram-bot/config.txt";
static const char *CACERT_PATH     = "sdmc:/switch/ssbot/cacert.pem";
static const char *CACERT_ROMFS    = "romfs:/cacert.pem";   // shipped in the NRO
static const char *ALBUM_DIR   = "sdmc:/emuMMC/RAW1/Nintendo/Album/";
static const char *API_BASE    = "https://api.telegram.org/bot";
static const int   WEB_PORT    = 7777;
static const int   MAX_FILES   = 4096;

// Hard caps — keep every allocation bounded (we build with -fno-exceptions,
// so a failed allocation would call std::terminate instead of throwing).
static const size_t WS_MAX_REQ    = 32 * 1024;
static const size_t WS_MAX_BODY   = 16 * 1024;
static const size_t MAX_TOKEN_LEN = 256;
static const size_t MAX_CHATID_LEN = 64;
static const size_t MAX_CHAT_IDS  = 64;

// Telegram allows 2..10 media per album
static const size_t TG_GROUP_MAX = 10;
static const size_t MAX_SELECTED = 100;

static const int SCREEN_W  = 1280;
static const int SCREEN_H  = 720;
static const int TOP_H     = 92;   // two rows: title/status, then game filter
static const int BOT_H     = 48;   // tall enough for 2x text
static const int COLS      = 4;
static const int THUMB_W   = 264;
static const int THUMB_H   = 149;  // ~16:9
static const int GAP       = 14;
static const int CARD_R    = 10;
static const int GRID_Y    = TOP_H + 6;
static const int GRID_BOT  = SCREEN_H - BOT_H - 4;

// Joystick button IDs
enum { BTN_A=0, BTN_B=1, BTN_X=2, BTN_Y=3,
       BTN_L=6, BTN_R=7, BTN_ZL=8, BTN_ZR=9,
       BTN_PLUS=10, BTN_MINUS=11,
       BTN_LEFT=12, BTN_UP=13, BTN_RIGHT=14, BTN_DOWN=15 };

// Real game names come from the console's album database (capsa) + ns.
// If this ever fails to build against your libnx, set this to 0: grouping still
// works, groups are just labelled by the hash in the screenshot filename.
#define SSBOT_USE_CAPS 1

// ─── Colors — Catppuccin Mocha palette ───────────────────────────────────────
// https://github.com/catppuccin/catppuccin
static const Uint32
    C_BG         = 0x1E1E2EFF,  // Base
    C_CARD       = 0x181825FF,  // Mantle
    C_CARD_SEL   = 0x313244FF,  // Surface0
    C_BORDER_SEL = 0xCBA6F7FF,  // Mauve
    C_BORDER_DIM = 0x45475AFF,  // Surface1
    C_TOPBAR     = 0x11111BFF,  // Crust
    C_BOTBAR     = 0x11111BFF,  // Crust
    C_TEXT       = 0xCDD6F4FF,  // Text
    C_TEXT_DIM   = 0xA6ADC8FF,  // Subtext0
    C_ACCENT     = 0xCBA6F7FF,  // Mauve
    C_SUCCESS    = 0xA6E3A1FF,  // Green
    C_WARN       = 0xF9E2AFFF,  // Yellow
    C_ERROR      = 0xF38BA8FF,  // Red
    C_SHADOW     = 0x00000066,
    C_SEP        = 0xCBA6F722;  // Mauve dim separator

// Catppuccin hint button colors
static const Uint32
    C_BLUE    = 0x89B4FAFF,  // Blue
    C_TEAL    = 0x94E2D5FF,  // Teal
    C_OVERLAY = 0x9399B2FF;  // Overlay2

// ─── Small string helpers ─────────────────────────────────────────────────────

static std::string trim(std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
}

// Strip control characters — they would corrupt the line-based config file.
static std::string sanitize(const std::string &s, size_t max_len) {
    std::string o;
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7F) continue;
        o += (char)c;
        if (o.size() >= max_len) break;
    }
    return trim(o);
}

static std::string lower(std::string s) {
    for (auto &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static std::vector<std::string> split_lines(const std::string &s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t nl = s.find('\n', start);
        size_t end = (nl == std::string::npos) ? s.size() : nl;
        std::string t = trim(s.substr(start, end - start));
        if (!t.empty()) out.push_back(t);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return out;
}

static std::string read_file(const char *path, size_t max_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return "";
    std::string out;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (out.size() + n > max_len) { out.clear(); break; }
        out.append(buf, n);
    }
    fclose(f);
    return out;
}

// ─── CA bundle ────────────────────────────────────────────────────────────────
// Resolved once at startup, before the web thread exists, so both threads can
// read the result without synchronisation.
//
// The NRO ships a bundle in romfs, but libcurl here is 7.69 — too old for
// CURLOPT_CAINFO_BLOB — so it has to be handed a path. Rather than bet on its
// TLS backend being able to fopen the "romfs:" device, the built-in copy is
// unpacked onto the SD card on first run and used from there; that also leaves
// users a real file they can replace with a newer bundle.

static bool        g_ca_ok     = false;
static const char *g_ca_path   = "";   // what CURLOPT_CAINFO is pointed at
static const char *g_ca_source = "";   // the same thing, worded for the UI

static const size_t CA_MAX = 4 * 1024 * 1024;

static bool is_bundle(const std::string &s) {
    return s.find("-----BEGIN CERTIFICATE-----") != std::string::npos;
}

static void ca_load() {
    g_ca_path = ""; g_ca_source = ""; g_ca_ok = false;

    // A bundle already sitting in the app folder wins — that is how a user
    // installs a newer one. Its contents are checked, not just its presence:
    // a truncated file would otherwise break every send with a cert error.
    if (is_bundle(read_file(CACERT_PATH, CA_MAX))) {
        g_ca_path = CACERT_PATH; g_ca_source = "sdmc:/switch/ssbot/cacert.pem";
        g_ca_ok = true;
        return;
    }

    // Otherwise unpack the copy built into the NRO next to config.txt.
    std::string pem = read_file(CACERT_ROMFS, CA_MAX);
    if (!is_bundle(pem)) return;

    mkdir(CONFIG_DIR, 0777);
    FILE *f = fopen(CACERT_PATH, "wb");
    if (f) {
        bool written = fwrite(pem.data(), 1, pem.size(), f) == pem.size();
        fclose(f);
        if (written) {
            g_ca_path = CACERT_PATH; g_ca_source = "unpacked by the app";
            g_ca_ok = true;
            return;
        }
    }

    // SD card not writable — read straight out of the NRO instead.
    g_ca_path = CACERT_ROMFS; g_ca_source = "built into the app";
    g_ca_ok = true;
}

// ─── Config ───────────────────────────────────────────────────────────────────

struct Config {
    std::string              token;
    std::vector<std::string> chatIds;
    bool                     insecureTls = false;  // skip TLS cert verification
    bool                     sendAsPhoto = true;   // sendPhoto vs sendDocument
};

static Config            g_cfg;
static std::atomic<bool> g_cfg_reload{false};

static Config cfg_read_file() {
    Config c;
    // Try new path first, fall back to old path
    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f) f = fopen(CONFIG_PATH_OLD, "r");
    if (!f) return c;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        std::string k = trim(line), v = trim(eq + 1);
        if (k == "bot_token" && !v.empty())      c.token = v;
        else if (k == "chat_id" && !v.empty()) {
            if (c.chatIds.size() < MAX_CHAT_IDS) c.chatIds.push_back(v);
        }
        else if (k == "insecure_tls")            c.insecureTls = (v == "1" || v == "true");
        else if (k == "send_as")                 c.sendAsPhoto = (v != "document");
    }
    fclose(f);
    return c;
}

static void cfg_load() {
    g_cfg = cfg_read_file();
}

static void cfg_save(const Config &c) {
    mkdir(CONFIG_DIR, 0777);
    FILE *f = fopen(CONFIG_PATH, "w");
    if (!f) return;
    fprintf(f, "bot_token=%s\n", c.token.c_str());
    for (auto &id : c.chatIds)
        fprintf(f, "chat_id=%s\n", id.c_str());
    fprintf(f, "insecure_tls=%d\n", c.insecureTls ? 1 : 0);
    fprintf(f, "send_as=%s\n", c.sendAsPhoto ? "photo" : "document");
    fclose(f);
}

// ─── Network helpers ──────────────────────────────────────────────────────────

static std::string get_local_ip() {
    // Use nifm service to get the Switch's IP address safely
    if (R_FAILED(nifmInitialize(NifmServiceType_User))) return {};
    u32 ip = 0;
    Result rc = nifmGetCurrentIpAddress(&ip);
    nifmExit();
    if (R_FAILED(rc) || ip == 0) return {};
    // ip is in little-endian host byte order on Switch
    char buf[32];
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
             ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, (ip >> 24) & 0xFF);
    return buf;
}

// ─── Web config PIN ───────────────────────────────────────────────────────────
// Regenerated on every launch; shown in the top bar and on the About screen.
// The web server refuses every request without it (HTTP Basic auth).

static char g_web_pin[8] = "000000";

static void pin_generate() {
    u32 r = 0;
    randomGet(&r, sizeof(r));
    snprintf(g_web_pin, sizeof(g_web_pin), "%06u", (unsigned)(r % 1000000u));
}

// ─── URL / form / HTML helpers ────────────────────────────────────────────────

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static std::string url_decode(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int hi = hexval(s[i + 1]), lo = hexval(s[i + 2]);
            if (hi >= 0 && lo >= 0) { out += (char)((hi << 4) | lo); i += 2; continue; }
        }
        out += (s[i] == '+') ? ' ' : s[i];
    }
    return out;
}

typedef std::vector<std::pair<std::string, std::string>> Form;

static Form parse_form(const std::string &body) {
    Form m;
    size_t start = 0;
    while (start <= body.size()) {
        size_t amp = body.find('&', start);
        size_t end  = (amp == std::string::npos) ? body.size() : amp;
        std::string tok = body.substr(start, end - start);
        size_t eq = tok.find('=');
        if (eq != std::string::npos)
            m.emplace_back(url_decode(tok.substr(0, eq)), url_decode(tok.substr(eq + 1)));
        if (amp == std::string::npos) break;
        start = amp + 1;
    }
    return m;
}

static std::string form_get(const Form &f, const char *key) {
    for (auto &kv : f) if (kv.first == key) return kv.second;
    return "";
}

static bool form_has(const Form &f, const char *key) {
    for (auto &kv : f) if (kv.first == key) return true;
    return false;
}

static std::string html_escape(const std::string &s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&':  o += "&amp;";  break;
            case '<':  o += "&lt;";   break;
            case '>':  o += "&gt;";   break;
            case '"':  o += "&quot;"; break;
            case '\'': o += "&#39;";  break;
            default:   o += c;
        }
    }
    return o;
}

static std::string json_escape(const std::string &s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
                else o += (char)c;   // UTF-8 passes through unchanged
        }
    }
    return o;
}

// Album screenshots are named YYYYMMDDHHMMSSmm-<32 hex>.jpg — the hex suffix is
// stable per game, so it works as a grouping key even without the album service.
static std::string parse_game_key(const std::string &fname) {
    size_t dash = fname.rfind('-');
    size_t dot  = fname.rfind('.');
    if (dash == std::string::npos || dot == std::string::npos || dot <= dash + 1)
        return "";
    std::string k = fname.substr(dash + 1, dot - dash - 1);
    if (k.size() != 32) return "";
    for (char c : k) if (hexval(c) < 0) return "";
    return lower(k);
}

// The leading timestamp, packed into one comparable integer. Used to match a
// file against the album database entry that knows its real title ID.
static u64 parse_shot_timekey(const std::string &fname) {
    if (fname.size() < 14) return 0;
    for (int i = 0; i < 14; i++)
        if (!isdigit((unsigned char)fname[i])) return 0;
    auto num = [&](int off, int len) {
        int v = 0;
        for (int i = 0; i < len; i++) v = v * 10 + (fname[off + i] - '0');
        return v;
    };
    int y = num(0, 4), mo = num(4, 2), d = num(6, 2);
    int h = num(8, 2), mi = num(10, 2), s = num(12, 2);
    if (mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    return ((u64)y << 40) | ((u64)mo << 32) | ((u64)d << 24) |
           ((u64)h << 16) | ((u64)mi << 8) | (u64)s;
}

static std::string b64_decode(const std::string &in) {
    static const char T[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, bits = -8;
    for (char ch : in) {
        if (ch == '=' || ch == '\r' || ch == '\n' || ch == ' ' || ch == '\0') break;
        const char *p = (const char *)memchr(T, ch, sizeof(T) - 1);
        if (!p) return {};  // invalid character — reject the whole blob
        val = (val << 6) | (int)(p - T);
        bits += 6;
        if (bits >= 0) { out += (char)((val >> bits) & 0xFF); bits -= 8; }
    }
    return out;
}

// ─── Web server ───────────────────────────────────────────────────────────────

static const char HTML_PAGE[] =
"<!DOCTYPE html><html lang='en'><head>"
"<meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>SSBot Config</title>"
"<style>"
"*{box-sizing:border-box;margin:0;padding:0}"
"body{font-family:system-ui,-apple-system,sans-serif;background:#0d0e1e;"
"color:#e2e2f2;min-height:100vh;display:flex;justify-content:center;"
"align-items:flex-start;padding:40px 16px}"
".card{background:#181929;border:1px solid #2a2b44;border-radius:16px;"
"padding:32px;width:100%;max-width:480px}"
"h1{font-size:28px;font-weight:700;color:#4488ff;letter-spacing:-.5px}"
".sub{color:#7070a0;font-size:14px;margin-top:4px;margin-bottom:28px}"
".saved{background:#0d2a18;border:1px solid #1a5a30;border-radius:10px;"
"padding:12px 16px;margin-bottom:20px;color:#33dd77;font-size:14px;display:flex;"
"align-items:center;gap:8px}"
".err{background:#2a0d10;border:1px solid #6a1a28;border-radius:10px;"
"padding:12px 16px;margin-bottom:20px;color:#ff6688;font-size:14px}"
"label{display:block;font-size:11px;font-weight:600;color:#7070a0;"
"text-transform:uppercase;letter-spacing:.8px;margin-bottom:6px;margin-top:20px}"
"input,textarea,select{width:100%;padding:11px 14px;background:#0d0e1e;"
"border:1px solid #2a2b44;border-radius:10px;color:#e2e2f2;font-size:14px;"
"transition:border-color .15s}"
"input:focus,textarea:focus,select:focus{outline:none;border-color:#4488ff}"
"textarea{resize:vertical;min-height:120px;font-family:monospace;font-size:13px;line-height:1.6}"
".hint{font-size:12px;color:#50508a;margin-top:6px}"
".row{display:flex;align-items:center;gap:10px;margin-top:4px}"
".row input[type=checkbox]{width:auto;margin:0;flex-shrink:0}"
"label.inline{margin:0;text-transform:none;letter-spacing:0;font-size:13px;"
"color:#c2c2dd;font-weight:400}"
"button{margin-top:28px;width:100%;padding:14px;background:#4488ff;"
"border:none;border-radius:10px;color:#fff;font-size:15px;font-weight:600;"
"cursor:pointer;letter-spacing:.2px;transition:background .15s}"
"button:hover{background:#5599ff}"
"button:active{background:#3377ee}"
".status{display:flex;align-items:center;gap:6px;font-size:12px;color:#7070a0;"
"margin-top:20px;padding-top:16px;border-top:1px solid #2a2b44}"
".dot{width:8px;height:8px;border-radius:50%;background:#33dd77;flex-shrink:0}"
"</style></head><body><div class='card'>"
"<h1>SSBot</h1>"
"<p class='sub'>Nintendo Switch &rarr; Telegram</p>"
"%%SAVED%%"
"%%ERROR%%"
"<form method='POST' action='/save'>"
"<label>Bot Token</label>"
"<input type='password' name='bot_token' value='' "
"placeholder='%%TOKENHINT%%' autocomplete='off'>"
"<p class='hint'>Leave blank to keep the token already saved</p>"
"<label>Chat IDs</label>"
"<textarea name='chat_ids' placeholder='-1001234567890&#10;987654321'>%%CHATIDS%%</textarea>"
"<p class='hint'>One ID per line &bull; Use negative numbers for groups &amp; channels</p>"
"<label>Send screenshots as</label>"
"<select name='send_as'>"
"<option value='photo'%%SELPHOTO%%>Photo &mdash; shows inline, Telegram recompresses</option>"
"<option value='document'%%SELDOC%%>File &mdash; original quality, no preview</option>"
"</select>"
"<p class='hint'>Multiple screenshots are sent as one album (up to 10 per message)</p>"
"<label>TLS</label>"
"<div class='row'><input type='checkbox' id='ins' name='insecure_tls' value='1'%%INSCHK%%>"
"<label for='ins' class='inline'>Allow insecure TLS (skip certificate check)</label></div>"
"<p class='hint'>%%CASTATUS%%</p>"
"<button type='submit'>Save Config</button>"
"</form>"
"<div class='status'><div class='dot'></div>SSBot running on Switch</div>"
"</div></body></html>";

static const char *http_status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 303: return "See Other";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 413: return "Payload Too Large";
        default:  return "Error";
    }
}

static void ws_reply(int fd, int code, const char *ct, const std::string &body) {
    char hdr[320];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n"
        "Content-Length: %zu\r\nCache-Control: no-store\r\n"
        "Connection: close\r\n\r\n",
        code, http_status_text(code), ct, body.size());
    send(fd, hdr, n, 0);
    if (!body.empty()) send(fd, body.c_str(), body.size(), 0);
}

static void ws_redirect(int fd, const char *location) {
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 303 See Other\r\nLocation: %s\r\n"
        "Cache-Control: no-store\r\nContent-Length: 0\r\n"
        "Connection: close\r\n\r\n", location);
    send(fd, hdr, n, 0);
}

static void ws_unauthorized(int fd) {
    static const char body[] =
        "<!DOCTYPE html><meta charset='utf-8'><title>SSBot</title>"
        "<body style='font-family:system-ui;background:#0d0e1e;color:#e2e2f2;"
        "padding:40px'><h1>SSBot</h1>"
        "<p>Enter the PIN shown on the Switch screen. Username can be anything.</p>"
        "</body>";
    char hdr[352];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic realm=\"SSBot config\", charset=\"UTF-8\"\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: %zu\r\nCache-Control: no-store\r\n"
        "Connection: close\r\n\r\n", sizeof(body) - 1);
    send(fd, hdr, n, 0);
    send(fd, body, sizeof(body) - 1, 0);
}

// Show the bot id but never the secret half of the token.
static std::string token_hint(const std::string &tok) {
    if (tok.empty()) return "1234567890:ABCdefGHIjklmNO...";
    size_t colon = tok.find(':');
    std::string id = (colon == std::string::npos) ? std::string("bot") : tok.substr(0, colon);
    return id + ":**********  (saved)";
}

static std::string build_html(bool saved, const std::string &error) {
    Config cur = cfg_read_file();

    std::string chatids_str;
    for (auto &id : cur.chatIds) { chatids_str += id; chatids_str += '\n'; }
    if (!chatids_str.empty() && chatids_str.back() == '\n')
        chatids_str.pop_back();

    std::string saved_block;
    if (saved) saved_block = "<div class='saved'><span>&#10003;</span> Config saved successfully!</div>";

    std::string error_block;
    if (!error.empty()) error_block = "<div class='err'>" + html_escape(error) + "</div>";

    std::string castatus = g_ca_ok
        ? "Server certificates are verified (CA bundle: "
          + html_escape(g_ca_source) + ")."
        : "No CA bundle &mdash; sending is blocked unless you allow insecure TLS.";

    std::string html = HTML_PAGE;
    // Single pass: never re-scan text we just inserted, so a value that happens
    // to contain a placeholder cannot loop forever.
    auto repl = [](std::string &s, const char *from, const std::string &to) {
        size_t p = 0, flen = strlen(from);
        while ((p = s.find(from, p)) != std::string::npos) {
            s.replace(p, flen, to);
            p += to.size();
        }
    };
    repl(html, "%%SAVED%%",     saved_block);
    repl(html, "%%ERROR%%",     error_block);
    repl(html, "%%TOKENHINT%%", html_escape(token_hint(cur.token)));
    repl(html, "%%CHATIDS%%",   html_escape(chatids_str));
    repl(html, "%%INSCHK%%",    cur.insecureTls ? " checked" : "");
    repl(html, "%%SELPHOTO%%",  cur.sendAsPhoto ? " selected" : "");
    repl(html, "%%SELDOC%%",    cur.sendAsPhoto ? "" : " selected");
    repl(html, "%%CASTATUS%%",  castatus);
    return html;
}

// Case-insensitive header lookup within the header block [0, head_len).
static std::string header_value(const std::string &req, size_t head_len, const char *name) {
    std::string lc  = lower(req.substr(0, head_len));
    std::string key = "\r\n" + lower(std::string(name)) + ":";
    size_t p = lc.find(key);
    if (p == std::string::npos) return "";
    size_t vs = p + key.size();
    size_t ve = lc.find("\r\n", vs);
    if (ve == std::string::npos) ve = head_len;
    return trim(req.substr(vs, ve - vs));
}

// Read a complete request: headers first, then exactly Content-Length bytes.
// A single recv() is NOT enough — browsers routinely split headers and body
// across TCP segments, and a truncated body used to be saved as an empty config.
static bool ws_read_request(int fd, std::string &req, size_t &body_pos) {
    char buf[2048];
    req.clear();
    size_t hend;
    for (;;) {
        hend = req.find("\r\n\r\n");
        if (hend != std::string::npos) break;
        if (req.size() >= WS_MAX_REQ) return false;
        int n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        req.append(buf, (size_t)n);
    }

    size_t head_len = hend + 4;
    body_pos = head_len;

    if (lower(header_value(req, head_len, "expect")).find("100-continue")
            != std::string::npos) {
        static const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
        send(fd, cont, sizeof(cont) - 1, 0);
    }

    long clen = 0;
    std::string cl = header_value(req, head_len, "content-length");
    if (!cl.empty()) {
        clen = strtol(cl.c_str(), nullptr, 10);
        if (clen < 0 || clen > (long)WS_MAX_BODY) return false;
    }

    while ((long)(req.size() - body_pos) < clen) {
        if (req.size() >= WS_MAX_REQ) return false;
        int n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) return false;
        req.append(buf, (size_t)n);
    }
    return true;
}

static bool ws_authorized(const std::string &req, size_t head_len) {
    std::string a = header_value(req, head_len, "authorization");
    if (a.size() < 7 || lower(a.substr(0, 6)) != "basic ") return false;
    std::string dec = b64_decode(trim(a.substr(6)));
    size_t colon = dec.find(':');
    if (colon == std::string::npos) return false;
    std::string pass = dec.substr(colon + 1);
    size_t pin_len = strlen(g_web_pin);
    if (pass.size() != pin_len) return false;
    unsigned diff = 0;
    for (size_t i = 0; i < pin_len; i++)
        diff |= (unsigned)((unsigned char)pass[i] ^ (unsigned char)g_web_pin[i]);
    return diff == 0;
}

static void ws_handle(int fd) {
    std::string req;
    size_t head_len = 0;
    if (!ws_read_request(fd, req, head_len)) return;

    if (!ws_authorized(req, head_len)) {
        bool guessed = !header_value(req, head_len, "authorization").empty();
        ws_unauthorized(fd);
        // Throttle PIN guessing: the accept loop is single-threaded, so a wrong
        // PIN costs the attacker a second. A request with no credentials at all
        // is just the browser asking for the prompt — don't stall that.
        if (guessed) svcSleepThread(1000000000ULL);
        return;
    }

    if (req.compare(0, 5, "POST ") == 0) {
        Form params = parse_form(req.substr(head_len));
        Config cur  = cfg_read_file();

        Config nc;
        std::string tok = sanitize(form_get(params, "bot_token"), MAX_TOKEN_LEN);
        nc.token = tok.empty() ? cur.token : tok;   // blank field = keep current
        for (auto &id : split_lines(form_get(params, "chat_ids"))) {
            std::string s = sanitize(id, MAX_CHATID_LEN);
            if (!s.empty() && nc.chatIds.size() < MAX_CHAT_IDS) nc.chatIds.push_back(s);
        }
        nc.insecureTls = form_has(params, "insecure_tls");
        nc.sendAsPhoto = (form_get(params, "send_as") != "document");

        if (nc.token.empty()) {
            ws_reply(fd, 400, "text/html; charset=utf-8",
                     build_html(false, "Nothing was saved: a bot token is required."));
            return;
        }

        cfg_save(nc);
        g_cfg_reload = true;
        ws_redirect(fd, "/?saved=1");
        return;
    }

    // Only look at the request line — a header must not be able to fake it.
    size_t eol = req.find("\r\n");
    std::string reqline = req.substr(0, eol == std::string::npos ? 0 : eol);
    bool saved = reqline.find("?saved=1") != std::string::npos;

    ws_reply(fd, 200, "text/html; charset=utf-8", build_html(saved, ""));
}

static std::atomic<bool> g_ws_stop{false};
static bool g_ws_started = false;
static Thread g_ws_thread;

static void web_server_func(void *) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return;

    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(WEB_PORT);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(srv, 4) < 0) {
        close(srv); return;
    }

    while (!g_ws_stop) {
        fd_set fds; FD_ZERO(&fds); FD_SET(srv, &fds);
        struct timeval tv{0, 100000}; // 100ms
        if (select(srv + 1, &fds, nullptr, nullptr, &tv) <= 0) continue;

        struct sockaddr_in cli{};
        socklen_t cli_len = sizeof(cli);
        int client = accept(srv, (struct sockaddr *)&cli, &cli_len);
        if (client < 0) continue;

        struct timeval rtv{5, 0};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &rtv, sizeof(rtv));
        ws_handle(client);
        close(client);
    }
    close(srv);
}

// ─── File scanning ────────────────────────────────────────────────────────────

struct FileEntry {
    std::string  path, name;
    std::string  gameKey;         // 32-hex suffix identifying the game
    int          group = 0;       // index into g_groups
    int          viewPos = -1;    // position in g_view, or -1 when filtered out
    bool         marked = false;  // picked for a multi-send
    SDL_Texture *tex = nullptr;   // cached GPU texture — built once, not per frame
    int          tw = 0, th = 0;  // source size of tex
    bool         failed = false;  // decode failed; don't retry every frame
};

struct GameGroup {
    std::string key;      // "" for the All entry and for unrecognised names
    std::string name;
    u64         titleId = 0;
    int         count = 0;
};

static std::vector<FileEntry> g_files;
static std::vector<GameGroup> g_groups;   // [0] is always "All screenshots"
static std::vector<int>       g_view;     // indices into g_files, after filtering
static int  g_filter = 0;                 // index into g_groups
static bool g_files_truncated = false;
static int  g_sel = 0, g_scroll = 0;      // indices into g_view

static void free_entry_tex(FileEntry &fe) {
    if (fe.tex) { SDL_DestroyTexture(fe.tex); fe.tex = nullptr; }
    fe.tw = fe.th = 0;
    fe.failed = false;
}

static int marked_count() {
    int n = 0;
    for (auto &fe : g_files) if (fe.marked) n++;
    return n;
}

static void clear_marks() {
    for (auto &fe : g_files) fe.marked = false;
}

static void scan_dir(const char *dp) {
    DIR *d = opendir(dp);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if ((int)g_files.size() >= MAX_FILES) { g_files_truncated = true; break; }
        if (e->d_name[0] == '.') continue;

        std::string full = std::string(dp) + e->d_name;
        const char *ext  = strrchr(e->d_name, '.');
        bool is_img = ext && (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg") ||
                              !strcasecmp(ext, ".png") || !strcasecmp(ext, ".bmp"));
        if (is_img) {
            FileEntry fe;
            fe.path = full;
            fe.name = e->d_name;
            g_files.push_back(std::move(fe));
            continue;
        }
        struct stat st;
        if (stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
            scan_dir((full + "/").c_str());
    }
    closedir(d);
}

// ─── Game grouping ────────────────────────────────────────────────────────────

#if SSBOT_USE_CAPS
// Ask the console which title each screenshot belongs to, then ask ns for its
// name. Entirely best-effort: if the album service can't see these files (for
// example running on sysMMC while reading an emuMMC album) the groups simply
// keep their hash-derived labels.
static void resolve_game_names() {
    std::vector<std::pair<u64, u64>> stamps;   // timestamp -> application id

    if (R_SUCCEEDED(capsaInitialize())) {
        for (int st = 0; st < 2; st++) {
            u64 total = 0;
            if (R_FAILED(capsaGetAlbumFileCount((CapsAlbumStorage)st, &total)) || !total)
                continue;
            if (total > 8192) total = 8192;
            std::vector<CapsAlbumEntry> ents(total);
            u64 got = 0;
            if (R_FAILED(capsaGetAlbumFileList((CapsAlbumStorage)st, &got,
                                               ents.data(), total)))
                continue;
            if (got > total) got = total;
            for (u64 i = 0; i < got; i++) {
                const CapsAlbumFileDateTime &d = ents[i].file_id.datetime;
                u64 key = ((u64)d.year << 40) | ((u64)d.month << 32) |
                          ((u64)d.day  << 24) | ((u64)d.hour  << 16) |
                          ((u64)d.minute << 8) | (u64)d.second;
                stamps.emplace_back(key, ents[i].file_id.application_id);
            }
        }
        capsaExit();
    }
    if (stamps.empty()) return;
    std::sort(stamps.begin(), stamps.end());

    for (auto &fe : g_files) {
        if (fe.group <= 0 || g_groups[fe.group].titleId) continue;
        u64 k = parse_shot_timekey(fe.name);
        if (!k) continue;
        auto it = std::lower_bound(stamps.begin(), stamps.end(),
                                   std::make_pair(k, (u64)0));
        if (it != stamps.end() && it->first == k)
            g_groups[fe.group].titleId = it->second;
    }

    if (R_FAILED(nsInitialize())) return;
    // NsApplicationControlData is ~128 KB — far too large for the stack.
    NsApplicationControlData *d =
        (NsApplicationControlData *)malloc(sizeof(NsApplicationControlData));
    if (d) {
        for (size_t i = 1; i < g_groups.size(); i++) {
            if (!g_groups[i].titleId) continue;
            u64 outsz = 0;
            if (R_FAILED(nsGetApplicationControlData(NsApplicationControlSource_Storage,
                    g_groups[i].titleId, d, sizeof(*d), &outsz)))
                continue;
            NacpLanguageEntry *le = nullptr;
            if (R_FAILED(nacpGetLanguageEntry(&d->nacp, &le)) || !le) continue;
            // NACP names are fixed-size and only NUL-terminated when short.
            // (strnlen is hidden by -std=c++17, so find the terminator manually.)
            const char *end = (const char *)memchr(le->name, 0, sizeof(le->name));
            size_t nlen = end ? (size_t)(end - le->name) : sizeof(le->name);
            std::string n(le->name, nlen);
            if (!n.empty()) g_groups[i].name = n;
        }
        free(d);
    }
    nsExit();
}
#else
static void resolve_game_names() {}
#endif

static void build_groups() {
    g_groups.clear();
    g_groups.push_back({"", "All screenshots", 0, (int)g_files.size()});

    for (auto &fe : g_files) {
        fe.gameKey = parse_game_key(fe.name);
        int gi = -1;
        for (size_t i = 1; i < g_groups.size(); i++)
            if (g_groups[i].key == fe.gameKey) { gi = (int)i; break; }
        if (gi < 0) {
            GameGroup g;
            g.key  = fe.gameKey;
            g.name = fe.gameKey.empty() ? "Unsorted"
                                        : "Game " + fe.gameKey.substr(0, 8);
            g_groups.push_back(g);
            gi = (int)g_groups.size() - 1;
        }
        fe.group = gi;
        g_groups[gi].count++;
    }

    resolve_game_names();

    // Sort the real groups by name, then re-point every file at its new index.
    std::sort(g_groups.begin() + 1, g_groups.end(),
              [](const GameGroup &a, const GameGroup &b) {
                  return lower(a.name) < lower(b.name);
              });
    for (auto &fe : g_files) {
        fe.group = 0;
        for (size_t i = 1; i < g_groups.size(); i++)
            if (g_groups[i].key == fe.gameKey) { fe.group = (int)i; break; }
    }
}

static void rebuild_view() {
    g_view.clear();
    for (auto &fe : g_files) fe.viewPos = -1;
    for (int i = 0; i < (int)g_files.size(); i++) {
        if (g_filter != 0 && g_files[i].group != g_filter) continue;
        g_files[i].viewPos = (int)g_view.size();
        g_view.push_back(i);
    }
    if (g_sel >= (int)g_view.size()) g_sel = (int)g_view.size() - 1;
    if (g_sel < 0) g_sel = 0;
    g_scroll = 0;
}

static void rescan() {
    for (auto &fe : g_files) free_entry_tex(fe);
    g_files.clear();
    g_files_truncated = false;
    g_filter = 0;
    g_sel = g_scroll = 0;
    scan_dir(ALBUM_DIR);
    std::reverse(g_files.begin(), g_files.end()); // newest first
    build_groups();
    rebuild_view();
}

// Current entry under the cursor, or nullptr when the view is empty.
static FileEntry *cur_entry() {
    if (g_sel < 0 || g_sel >= (int)g_view.size()) return nullptr;
    return &g_files[g_view[g_sel]];
}

// ─── Image loading ────────────────────────────────────────────────────────────

static SDL_Surface *img_load_scaled(const char *path, int max_w, int max_h) {
    SDL_RWops *rw = SDL_RWFromFile(path, "rb");
    if (!rw) return nullptr;
    SDL_Surface *img = IMG_Load_RW(rw, 1);
    if (!img) return nullptr;
    if (img->w > max_w || img->h > max_h) {
        double s = fmin((double)max_w / img->w, (double)max_h / img->h);
        int nw = (int)(img->w * s), nh = (int)(img->h * s);
        SDL_Surface *sc = SDL_CreateRGBSurface(0, nw, nh, 32,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
        if (sc) {
            SDL_BlitScaled(img, nullptr, sc, nullptr);
            SDL_FreeSurface(img);
            img = sc;
        }
    }
    return img;
}

// Decoding is expensive; spread it over frames so scrolling stays smooth.
static int g_decode_budget = 0;

static void ensure_thumb(SDL_Renderer *ren, int idx) {
    if (idx < 0 || idx >= (int)g_files.size()) return;
    FileEntry &fe = g_files[idx];
    if (fe.tex || fe.failed) return;
    if (g_decode_budget <= 0) return;
    g_decode_budget--;

    SDL_Surface *s = img_load_scaled(fe.path.c_str(), THUMB_W * 2, THUMB_H * 2);
    if (!s) { fe.failed = true; return; }
    fe.tw = s->w; fe.th = s->h;
    fe.tex = SDL_CreateTextureFromSurface(ren, s);
    SDL_FreeSurface(s);
    if (!fe.tex) fe.failed = true;
}

// Keep textures only for entries near the cursor *in the current view* —
// anything filtered out (viewPos == -1) is released too.
static void evict_thumbs() {
    int lo = g_sel - COLS * 5, hi = g_sel + COLS * 5;
    for (auto &fe : g_files) {
        if (fe.viewPos >= lo && fe.viewPos <= hi) continue;
        free_entry_tex(fe);
    }
}

// ─── Telegram send ────────────────────────────────────────────────────────────

enum { TG_OK = 0, TG_FAIL = -1, TG_NO_CA = -2 };

static const char *mime_for_path(const char *path) {
    const char *ext = strrchr(path, '.');
    if (!ext) return "application/octet-stream";
    if (!strcasecmp(ext, ".png"))  return "image/png";
    if (!strcasecmp(ext, ".bmp"))  return "image/bmp";
    if (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg")) return "image/jpeg";
    return "application/octet-stream";
}

struct Buf { char *d = nullptr; size_t l = 0; };
static size_t wcb(void *p, size_t sz, size_t n, void *u) {
    Buf *b = (Buf *)u; size_t t = sz * n;
    char *nd = (char *)realloc(b->d, b->l + t + 1);
    if (!nd) return 0;
    b->d = nd;
    memcpy(b->d + b->l, p, t); b->l += t; b->d[b->l] = 0;
    return t;
}

static const char *basename_of(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

// Attach one screenshot as a multipart part. curl_mime streams straight from
// disk, so nothing is buffered in RAM.
static bool mime_add_file(curl_mime *mime, const char *part_name, const char *path) {
    curl_mimepart *part = curl_mime_addpart(mime);
    curl_mime_name(part, part_name);
    if (curl_mime_filedata(part, path) != CURLE_OK) return false;
    curl_mime_filename(part, basename_of(path));
    curl_mime_type(part, mime_for_path(path));
    return true;
}

// Shared easy-handle setup; `mime` is owned by the caller.
static int tg_perform(const char *method, curl_mime *mime, CURL *c, bool have_ca) {
    char url[1024];
    snprintf(url, sizeof(url), "%s%s/%s", API_BASE, g_cfg.token.c_str(), method);

    Buf resp{};
    curl_easy_setopt(c, CURLOPT_URL,           url);
    curl_easy_setopt(c, CURLOPT_MIMEPOST,      mime);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wcb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA,     &resp);
    curl_easy_setopt(c, CURLOPT_TIMEOUT,       180L);

    if (have_ca) {
        curl_easy_setopt(c, CURLOPT_CAINFO,         g_ca_path);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    } else {
        // Explicitly opted into by the user via insecure_tls=1.
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    }

    CURLcode cr = curl_easy_perform(c);
    long http = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http);
    free(resp.d);
    return (cr == CURLE_OK && http == 200) ? TG_OK : TG_FAIL;
}

// One screenshot: sendPhoto (inline preview) or sendDocument (original file).
static int tg_send_one(const char *path, const char *caption,
                       const char *chat_id, bool as_photo) {
    bool have_ca = g_ca_ok;
    if (!have_ca && !g_cfg.insecureTls) return TG_NO_CA;

    CURL *c = curl_easy_init();
    if (!c) return TG_FAIL;
    curl_mime *mime = curl_mime_init(c);
    if (!mime) { curl_easy_cleanup(c); return TG_FAIL; }

    curl_mimepart *part = curl_mime_addpart(mime);
    curl_mime_name(part, "chat_id");
    curl_mime_data(part, chat_id, CURL_ZERO_TERMINATED);

    if (!mime_add_file(mime, as_photo ? "photo" : "document", path)) {
        curl_mime_free(mime); curl_easy_cleanup(c); return TG_FAIL;
    }

    if (caption && *caption) {
        part = curl_mime_addpart(mime);
        curl_mime_name(part, "caption");
        curl_mime_data(part, caption, CURL_ZERO_TERMINATED);
    }

    int rc = tg_perform(as_photo ? "sendPhoto" : "sendDocument", mime, c, have_ca);
    curl_mime_free(mime); curl_easy_cleanup(c);
    return rc;
}

// 2..10 screenshots as a single Telegram album. The `media` field is a JSON
// array whose entries point at the attached parts via attach://<name>.
static int tg_send_group(const std::vector<std::string> &paths, const char *caption,
                         const char *chat_id, bool as_photo) {
    bool have_ca = g_ca_ok;
    if (!have_ca && !g_cfg.insecureTls) return TG_NO_CA;
    if (paths.size() < 2 || paths.size() > TG_GROUP_MAX) return TG_FAIL;

    CURL *c = curl_easy_init();
    if (!c) return TG_FAIL;
    curl_mime *mime = curl_mime_init(c);
    if (!mime) { curl_easy_cleanup(c); return TG_FAIL; }

    std::string js = "[";
    for (size_t i = 0; i < paths.size(); i++) {
        char nm[8];
        snprintf(nm, sizeof(nm), "f%d", (int)i);
        if (i) js += ",";
        js += "{\"type\":\"";
        js += as_photo ? "photo" : "document";
        js += "\",\"media\":\"attach://";
        js += nm;
        js += "\"";
        // Telegram shows the first item's caption as the album caption.
        if (i == 0 && caption && *caption) {
            js += ",\"caption\":\"";
            js += json_escape(caption);
            js += "\"";
        }
        js += "}";
    }
    js += "]";

    curl_mimepart *part = curl_mime_addpart(mime);
    curl_mime_name(part, "chat_id");
    curl_mime_data(part, chat_id, CURL_ZERO_TERMINATED);

    part = curl_mime_addpart(mime);
    curl_mime_name(part, "media");
    curl_mime_data(part, js.c_str(), CURL_ZERO_TERMINATED);

    for (size_t i = 0; i < paths.size(); i++) {
        char nm[8];
        snprintf(nm, sizeof(nm), "f%d", (int)i);
        if (!mime_add_file(mime, nm, paths[i].c_str())) {
            curl_mime_free(mime); curl_easy_cleanup(c); return TG_FAIL;
        }
    }

    int rc = tg_perform("sendMediaGroup", mime, c, have_ca);
    curl_mime_free(mime); curl_easy_cleanup(c);
    return rc;
}

// One batch of at most TG_GROUP_MAX files; picks the right API automatically.
static int tg_send_batch(const std::vector<std::string> &paths, const char *caption,
                         const char *chat_id, bool as_photo) {
    if (paths.empty()) return TG_FAIL;
    if (paths.size() == 1)
        return tg_send_one(paths[0].c_str(), caption, chat_id, as_photo);
    return tg_send_group(paths, caption, chat_id, as_photo);
}

// ─── UI primitives ────────────────────────────────────────────────────────────

static void fill_rect(SDL_Renderer *r, int x, int y, int w, int h, Uint32 col) {
    SDL_SetRenderDrawColor(r, col>>24, (col>>16)&0xFF, (col>>8)&0xFF, col&0xFF);
    SDL_Rect rc{x, y, w, h};
    SDL_RenderFillRect(r, &rc);
}

static void fill_rr(SDL_Renderer *r, int x, int y, int w, int h, int rad, Uint32 col) {
    roundedBoxColor(r, x, y, x + w, y + h, rad, col);
}

static void stroke_rr(SDL_Renderer *r, int x, int y, int w, int h, int rad, Uint32 col) {
    roundedRectangleColor(r, x, y, x + w, y + h, rad, col);
}

static void text(SDL_Renderer *r, int x, int y, const char *s, Uint32 col) {
    stringColor(r, x, y, s, col);
}

// Shadow text (draws text in dark below, then color on top)
static void text_shadow(SDL_Renderer *r, int x, int y, const char *s, Uint32 col) {
    stringColor(r, x+1, y+1, s, 0x00000066);
    stringColor(r, x,   y,   s, col);
}

// 2× scaled text, rendered into a texture once and cached. Without the cache
// this allocated and destroyed a texture for every string, every frame.
struct TextTex { Uint32 col; std::string s; SDL_Texture *tex; int w, h; };
static std::vector<TextTex> g_txt_cache;
static const size_t TXT_CACHE_MAX = 128;

static void txt_cache_clear() {
    for (auto &t : g_txt_cache) if (t.tex) SDL_DestroyTexture(t.tex);
    g_txt_cache.clear();
}

static void text_big(SDL_Renderer *ren, int x, int y, const char *s, Uint32 col) {
    if (!s || !*s) return;

    for (auto &t : g_txt_cache) {
        if (t.col == col && t.s == s) {
            SDL_Rect dst{x, y, t.w * 2, t.h * 2};
            SDL_RenderCopy(ren, t.tex, nullptr, &dst);
            return;
        }
    }

    int sw = (int)strlen(s) * 8, sh = 8;
    SDL_Texture *rt = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA8888,
                                        SDL_TEXTUREACCESS_TARGET, sw, sh);
    if (!rt) { stringColor(ren, x, y, s, col); return; }

    SDL_SetTextureBlendMode(rt, SDL_BLENDMODE_BLEND);
    SDL_SetRenderTarget(ren, rt);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 0); // transparent bg
    SDL_RenderClear(ren);
    stringColor(ren, 0, 0, s, col);
    SDL_SetRenderTarget(ren, nullptr);        // back to framebuffer
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    if (g_txt_cache.size() >= TXT_CACHE_MAX) txt_cache_clear();
    g_txt_cache.push_back({col, s, rt, sw, sh});

    SDL_Rect dst = {x, y, sw * 2, sh * 2};
    SDL_RenderCopy(ren, rt, nullptr, &dst);
}

// Truncate to fit in pixel_width (8px per char for SDL2_gfx font)
static std::string trunc_str(const std::string &s, int pixel_w) {
    int max_c = pixel_w / 8;
    if (max_c < 3) return "";
    if ((int)s.size() <= max_c) return s;
    return s.substr(0, max_c - 2) + "..";
}

// ─── Overlay message ─────────────────────────────────────────────────────────

enum MsgKind { MSG_NONE, MSG_SENDING, MSG_OK, MSG_FAIL };
static struct { MsgKind kind; int ttl; std::string text; } g_msg{};

static void msg_show(MsgKind k, const std::string &t, int ttl = 180) {
    g_msg = {k, ttl, t};
}

static void msg_draw(SDL_Renderer *ren) {
    if (g_msg.kind == MSG_NONE) return;
    if (g_msg.ttl > 0) g_msg.ttl--;
    if (g_msg.ttl == 0) { g_msg.kind = MSG_NONE; return; }

    Uint32 bg, border;
    switch (g_msg.kind) {
        case MSG_OK:      bg = 0x0D2A18EE; border = C_SUCCESS; break;
        case MSG_FAIL:    bg = 0x2A0D0DEE; border = C_ERROR;   break;
        case MSG_SENDING: bg = 0x0D1528EE; border = C_ACCENT;  break;
        default: return;
    }

    int tw = (int)g_msg.text.size() * 8;
    int mw = tw + 60; if (mw < 360) mw = 360;
    int mh = 56;
    int mx = (SCREEN_W - mw) / 2, my = (SCREEN_H - mh) / 2;
    fill_rr(ren, mx, my, mw, mh, 12, bg);
    stroke_rr(ren, mx, my, mw, mh, 12, border);
    text_shadow(ren, mx + (mw - tw) / 2, my + (mh - 8) / 2, g_msg.text.c_str(), C_TEXT);
}

// ─── Chat picker dialog ───────────────────────────────────────────────────────

// Fills `out` with the chat IDs to send to. Returns false if cancelled.
// If only one chat is configured it is returned immediately without a dialog.
static bool chat_pick(SDL_Renderer *ren, std::vector<std::string> &out) {
    out.clear();
    if (g_cfg.chatIds.empty()) return false;
    if (g_cfg.chatIds.size() == 1) { out = g_cfg.chatIds; return true; }

    // Items: 0 = ALL, 1..n = individual chats
    int n_chats = (int)g_cfg.chatIds.size();
    int n_items = n_chats + 1; // +1 for ALL
    int picked  = 0;
    SDL_Event ev;

    while (appletMainLoop()) {
        while (SDL_PollEvent(&ev)) {
            if (ev.type != SDL_JOYBUTTONDOWN || ev.jbutton.which != 0) continue;
            int btn = ev.jbutton.button;
            if (btn == BTN_DOWN && picked + 1 < n_items) picked++;
            if (btn == BTN_UP   && picked > 0)           picked--;
            if (btn == BTN_A) {
                if (picked == 0) out = g_cfg.chatIds;             // ALL
                else             out.push_back(g_cfg.chatIds[picked - 1]);
                return true;
            }
            if (btn == BTN_B || btn == BTN_PLUS) return false;
        }

        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
        fill_rect(ren, 0, 0, SCREEN_W, SCREEN_H, 0x000000AA);

        int iw     = 560;
        int item_h = 50, pad = 10;
        int ih     = 68 + n_items * (item_h + pad) + pad + 40;
        int ix     = (SCREEN_W - iw) / 2;
        int iy     = (SCREEN_H - ih) / 2;

        fill_rr(ren, ix, iy, iw, ih, 14, 0x10112AFF);
        stroke_rr(ren, ix, iy, iw, ih, 14, 0x4488FF44);

        text_big(ren, ix + 20, iy + 16, "Send to...", C_TEXT);
        hlineColor(ren, ix + 16, ix + iw - 16, iy + 50, C_SEP);

        for (int i = 0; i < n_items; i++) {
            int cy   = iy + 60 + i * (item_h + pad);
            bool sel = i == picked;
            fill_rr(ren, ix + pad, cy, iw - pad*2, item_h, 8,
                    sel ? 0x4488FF22 : 0x1A1B2EFF);
            if (sel) stroke_rr(ren, ix + pad, cy, iw - pad*2, item_h, 8, C_BORDER_SEL);

            filledCircleColor(ren, ix + pad + 22, cy + item_h/2, 5,
                              sel ? C_ACCENT : C_BORDER_DIM);

            std::string label = (i == 0)
                ? "ALL chats (" + std::to_string(n_chats) + ")"
                : trunc_str(g_cfg.chatIds[i - 1], (iw - 80) / 8);
            text_big(ren, ix + pad + 36, cy + (item_h - 16) / 2,
                     label.c_str(), sel ? C_TEXT : C_TEXT_DIM);
        }

        text_big(ren, ix + 20, iy + ih - 32, "A=confirm  B=cancel", C_TEXT_DIM);
        SDL_RenderPresent(ren);
        SDL_Delay(16);
    }
    return false;
}

static std::string g_local_ip; // declared here so show_about() can use it

// One-line description of the current TLS posture, shared by About and errors.
static const char *tls_status_line(Uint32 *col_out) {
    if (g_ca_ok) {
        if (col_out) *col_out = C_SUCCESS;
        return "TLS: certificates verified";
    }
    if (g_cfg.insecureTls) {
        if (col_out) *col_out = C_WARN;
        return "TLS: INSECURE - verification disabled";
    }
    if (col_out) *col_out = C_ERROR;
    return "TLS: blocked - cacert.pem missing";
}

// ─── About screen ─────────────────────────────────────────────────────────────

static void show_about(SDL_Renderer *ren) {
    SDL_Event ev;
    while (appletMainLoop()) {
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_JOYBUTTONDOWN && ev.jbutton.which == 0) {
                int btn = ev.jbutton.button;
                if (btn == BTN_B || btn == BTN_MINUS || btn == BTN_PLUS || btn == BTN_A)
                    return;
            }
        }

        SDL_SetRenderDrawColor(ren, 0x1E, 0x1E, 0x2E, 255);
        SDL_RenderClear(ren);

        // Card — centered on screen
        int cw = 660, ch = 560;
        int cx = (SCREEN_W - cw) / 2;
        int cy = (SCREEN_H - ch) / 2;

        fill_rr(ren, cx, cy, cw, ch, 16, C_CARD);
        stroke_rr(ren, cx, cy, cw, ch, 16, C_BORDER_SEL & 0xFFFFFF88);

        int lx = cx + 28;
        int y  = cy + 20;

        // Title
        text_big(ren, lx, y, "SSBot  v2.2", C_ACCENT);            y += 26;
        text(ren, lx, y, "Screenshot Bot for Nintendo Switch", C_TEXT_DIM); y += 16;
        hlineColor(ren, cx + 20, cx + cw - 20, y, C_SEP);         y += 14;

        // Author
        text_big(ren, lx, y, "Developer:", C_TEXT_DIM);            y += 22;
        text_big(ren, lx + 20, y, "fungalspores", C_ACCENT);       y += 22;
        text_big(ren, lx, y, "Telegram:", C_TEXT_DIM);             y += 22;
        text_big(ren, lx + 20, y, "t.me/fspores", C_ACCENT);       y += 18;
        hlineColor(ren, cx + 20, cx + cw - 20, y, C_SEP);         y += 14;

        // Controls
        text_big(ren, lx, y, "Controls:", C_TEXT_DIM);             y += 22;
        struct { const char *k; const char *v; Uint32 col; } ctrls[] = {
            {"A",   "Send selection (or current shot)", C_ACCENT},
            {"X",   "Select / deselect screenshot",     C_SUCCESS},
            {"ZL",  "Clear the whole selection",        C_SUCCESS},
            {"L/R", "Filter by game",                   C_WARN},
            {"ZR",  "Toggle send mode: photo / file",   C_BLUE},
            {"Y",   "Fullscreen preview",               C_BLUE},
            {"B",   "Refresh list",                     C_TEAL},
            {"+",   "Exit",                             C_TEXT_DIM},
        };
        for (auto &c : ctrls) {
            int kw = (int)strlen(c.k) * 16 + 12;
            fill_rr(ren, lx, y,   kw, 20, 4, 0x000000FF);
            stroke_rr(ren, lx, y, kw, 20, 4, c.col);
            text_big(ren, lx + 6, y + 2, c.k, c.col);
            text(ren, lx + kw + 10, y + 6, c.v, C_TEXT);
            y += 22;
        }
        hlineColor(ren, cx + 20, cx + cw - 20, y, C_SEP);         y += 14;

        // Web config URL + PIN
        if (!g_local_ip.empty()) {
            char url[64];
            snprintf(url, sizeof(url), "%s:%d", g_local_ip.c_str(), WEB_PORT);
            text(ren, lx, y, "Configure via browser:", C_TEXT_DIM); y += 18;
            text_big(ren, lx, y, url, C_ACCENT);                    y += 24;
            char pin[64];
            snprintf(pin, sizeof(pin), "PIN  %s", g_web_pin);
            text_big(ren, lx, y, pin, C_SUCCESS);                   y += 22;
        }

        text(ren, lx, y, g_cfg.sendAsPhoto
                 ? "Sending as: photo (inline preview, recompressed)"
                 : "Sending as: file (original quality)", C_TEXT_DIM);   y += 16;

        Uint32 tcol = C_TEXT_DIM;
        const char *tls = tls_status_line(&tcol);
        text(ren, lx, y, tls, tcol);

        // Close hint — pinned to bottom of card, always below content
        int hy = cy + ch - 32;
        hlineColor(ren, cx + 20, cx + cw - 20, hy - 6, C_SEP);
        int hw = (int)strlen("Press B to close") * 16;
        text_big(ren, cx + (cw - hw) / 2, hy, "Press B to close", C_TEXT_DIM);

        SDL_RenderPresent(ren);
        SDL_Delay(16);
    }
}

// ─── Main UI: top bar, grid, bottom bar ──────────────────────────────────────

static void draw_topbar(SDL_Renderer *ren) {
    fill_rect(ren, 0, 0, SCREEN_W, TOP_H, C_TOPBAR);
    hlineColor(ren, 0, SCREEN_W, TOP_H, C_SEP);

    // ── Row 1: title · count · web config ─────────────────────────────────
    text_big(ren, 20, 12, "SSBot", C_ACCENT);

    char cnt[48];
    snprintf(cnt, sizeof(cnt), g_files_truncated ? "%d screenshots (limit)"
                                                 : "%d screenshots", (int)g_files.size());
    int cw = (int)strlen(cnt) * 16;
    text_big(ren, (SCREEN_W - cw) / 2, 12, cnt, g_files_truncated ? C_WARN : C_TEXT_DIM);

    if (!g_local_ip.empty()) {
        char ipport[48];
        snprintf(ipport, sizeof(ipport), "%s:%d", g_local_ip.c_str(), WEB_PORT);
        int ipw = (int)strlen(ipport) * 16;
        int ux  = SCREEN_W - ipw - 20;

        char lbl[48];
        snprintf(lbl, sizeof(lbl), "Web PIN %s", g_web_pin);
        text(ren, SCREEN_W - (int)strlen(lbl) * 8 - 20, 8, lbl, C_TEXT_DIM);

        filledCircleColor(ren, ux - 12, 24 + 8, 4, C_SUCCESS);
        text_big(ren, ux, 24, ipport, C_ACCENT);
    } else {
        text_big(ren, SCREEN_W - 144, 16, "No WiFi", C_ERROR);
    }

    hlineColor(ren, 20, SCREEN_W - 20, 48, C_SEP);

    // ── Row 2: selection count · game filter · send mode ──────────────────
    int n_marked = marked_count();
    if (n_marked > 0) {
        char selbuf[48];
        snprintf(selbuf, sizeof(selbuf), "%d selected", n_marked);
        text_big(ren, 20, 58, selbuf, C_SUCCESS);
    }

    if (!g_groups.empty()) {
        const GameGroup &g = g_groups[g_filter];
        char fl[128];
        snprintf(fl, sizeof(fl), "< L   %s (%d)   R >",
                 trunc_str(g.name, 26 * 8).c_str(), g.count);
        int flw = (int)strlen(fl) * 16;
        text_big(ren, (SCREEN_W - flw) / 2, 58,
                 fl, g_filter == 0 ? C_TEXT_DIM : C_TEXT);
    }

    const char *mode = g_cfg.sendAsPhoto ? "PHOTO" : "FILE";
    Uint32 mcol = g_cfg.sendAsPhoto ? C_BLUE : C_TEAL;
    int mw = (int)strlen(mode) * 16 + 14;
    int mx = SCREEN_W - mw - 20;
    fill_rr(ren, mx, 56, mw, 22, 5, 0x000000FF);
    stroke_rr(ren, mx, 56, mw, 22, 5, mcol);
    text_big(ren, mx + 7, 59, mode, mcol);
}

static void draw_botbar(SDL_Renderer *ren) {
    fill_rect(ren, 0, SCREEN_H - BOT_H, SCREEN_W, BOT_H, C_TOPBAR);
    hlineColor(ren, 0, SCREEN_W, SCREEN_H - BOT_H, C_SEP);

    // 2x text = 16px tall; badge height = 22px to contain it
    int ty  = SCREEN_H - BOT_H + (BOT_H - 16) / 2; // text y (16px)
    int by  = SCREEN_H - BOT_H + (BOT_H - 22) / 2; // badge y (22px)
    int x   = 16;

    auto hint = [&](const char *btn, const char *label, Uint32 col) {
        int bw = (int)strlen(btn) * 16 + 14;
        fill_rr(ren, x, by, bw, 22, 5, 0x000000FF);          // black fill
        stroke_rr(ren, x, by, bw, 22, 5, col);               // colored border
        text_big(ren, x + 7, ty, btn, col);                   // colored letter
        x += bw + 6;
        text_big(ren, x, ty, label, C_TEXT);
        x += (int)strlen(label) * 16 + 20;
    };

    // Fits in 1280px: 1184 used with every hint below drawn.
    hint("A",   "Send",    C_ACCENT);   // Mauve
    hint("X",   "Select",  C_SUCCESS);  // Green
    hint("L/R", "Game",    C_WARN);     // Yellow
    hint("ZR",  "Mode",    C_BLUE);     // Blue — photo / file
    hint("Y",   "Preview", C_BLUE);     // Blue
    hint("B",   "Refresh", C_TEAL);     // Teal
    hint("-",   "About",   C_OVERLAY);  // Overlay2
    hint("+",   "Exit",    C_TEXT_DIM);
}

static void draw_grid(SDL_Renderer *ren) {
    g_decode_budget = 2;  // at most 2 image decodes per frame

    int gx = (SCREEN_W - (COLS * THUMB_W + (COLS - 1) * GAP)) / 2;
    int row_h     = THUMB_H + 20 + GAP;
    int rows_vis  = (GRID_BOT - GRID_Y) / row_h;
    if (rows_vis < 1) rows_vis = 1;

    int total = (int)g_view.size();
    for (int i = 0; i < COLS * rows_vis; i++) {
        int vidx = g_scroll * COLS + i;
        if (vidx >= total) break;
        int idx = g_view[vidx];
        int col = i % COLS, row = i / COLS;
        int x   = gx + col * (THUMB_W + GAP);
        int y   = GRID_Y + row * row_h;
        bool sel = vidx == g_sel;

        int card_h = THUMB_H + 20;

        // Drop shadow
        fill_rr(ren, x + 3, y + 3, THUMB_W, card_h, CARD_R, C_SHADOW);

        // Card body
        fill_rr(ren, x, y, THUMB_W, card_h, CARD_R, sel ? C_CARD_SEL : C_CARD);

        // Selection glow border
        if (sel) {
            stroke_rr(ren, x - 1, y - 1, THUMB_W + 2, card_h + 2, CARD_R + 1, C_BORDER_SEL);
            stroke_rr(ren, x - 2, y - 2, THUMB_W + 4, card_h + 4, CARD_R + 2,
                      C_BORDER_SEL & 0xFFFFFF44);
        } else {
            stroke_rr(ren, x, y, THUMB_W, card_h, CARD_R, C_BORDER_DIM);
        }

        // Thumbnail — texture is built once and reused across frames
        ensure_thumb(ren, idx);
        FileEntry &fe = g_files[idx];
        if (fe.tex) {
            double sc = fmin((double)(THUMB_W - 8) / fe.tw, (double)(THUMB_H - 6) / fe.th);
            int tw = (int)(fe.tw * sc), th = (int)(fe.th * sc);
            SDL_Rect dst{x + (THUMB_W - tw) / 2, y + 3 + (THUMB_H - 6 - th) / 2, tw, th};
            SDL_RenderCopy(ren, fe.tex, nullptr, &dst);
        } else {
            // Placeholder
            fill_rr(ren, x + 8, y + 8, THUMB_W - 16, THUMB_H - 12, 6, 0x121322FF);
            text(ren, x + THUMB_W / 2 - 4, y + THUMB_H / 2 - 4,
                 fe.failed ? "!" : "?", fe.failed ? C_ERROR : C_TEXT_DIM);
        }

        // Selection check mark, top-left corner of the card
        if (fe.marked) {
            filledCircleColor(ren, x + 20, y + 20, 12, C_SUCCESS);
            aacircleColor(ren, x + 20, y + 20, 12, C_SUCCESS);
            thickLineColor(ren, x + 14, y + 20, x + 18, y + 25, 3, 0x11111BFF);
            thickLineColor(ren, x + 18, y + 25, x + 27, y + 14, 3, 0x11111BFF);
        }

        // Filename label under image
        std::string name = trunc_str(fe.name, THUMB_W - 8);
        int tx = x + (THUMB_W - (int)name.size() * 8) / 2;
        text(ren, tx, y + THUMB_H + 6, name.c_str(), sel ? C_TEXT : C_TEXT_DIM);
    }

    if (total == 0)
        text_big(ren, (SCREEN_W - 21 * 16) / 2, GRID_Y + 80,
                 "No screenshots here.", C_TEXT_DIM);

    evict_thumbs();
}

// ─── Main ────────────────────────────────────────────────────────────────────

int main(int argc, char *argv[]) {
    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_ALL);
    romfsInit();          // provides the built-in CA bundle
    cfg_load();
    ca_load();            // before the web thread starts — both threads read it
    pin_generate();

    g_local_ip = get_local_ip();

    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_JOYSTICK);
    IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG);

    SDL_Window *win = SDL_CreateWindow("SSBot",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        SCREEN_W, SCREEN_H, SDL_WINDOW_SHOWN);
    if (!win) {
        IMG_Quit(); SDL_Quit();
        curl_global_cleanup(); socketExit();
        return 0;
    }

    SDL_Renderer *ren = SDL_CreateRenderer(win, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) {
        SDL_DestroyWindow(win); IMG_Quit(); SDL_Quit();
        curl_global_cleanup(); socketExit();
        return 0;
    }
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    SDL_JoystickEventState(SDL_ENABLE);
    SDL_Joystick *joy = SDL_JoystickOpen(0);

    // Start web config server thread (cpu_id=-2 = default core, always safe)
    if (R_SUCCEEDED(threadCreate(&g_ws_thread, web_server_func, nullptr, nullptr, 128 * 1024, 0x2D, -2))) {
        if (R_SUCCEEDED(threadStart(&g_ws_thread))) {
            g_ws_started = true;
        } else {
            threadClose(&g_ws_thread);
        }
    }

    rescan();

    if (!g_ca_ok && !g_cfg.insecureTls)
        msg_show(MSG_FAIL, "No CA bundle - see README", 360);

    bool quit = false;
    SDL_Event ev;

    while (!quit && appletMainLoop()) {
        // Hot-reload config saved via web
        if (g_cfg_reload.exchange(false)) {
            cfg_load();
            g_local_ip = get_local_ip();
            msg_show(MSG_OK, "Config reloaded from web!");
        }

        while (SDL_PollEvent(&ev)) {
            if (ev.type != SDL_JOYBUTTONDOWN || ev.jbutton.which != 0) continue;
            int btn = ev.jbutton.button;
            int sz  = (int)g_view.size();

            if (btn == BTN_PLUS) { quit = true; break; }

            // Navigation
            int row_h    = THUMB_H + 20 + GAP;
            int rows_vis = (GRID_BOT - GRID_Y) / row_h;
            if (rows_vis < 1) rows_vis = 1;
            int rows_tot = (sz + COLS - 1) / COLS;
            int cr = g_sel / COLS, cc = g_sel % COLS;

            if (btn == BTN_RIGHT && g_sel + 1 < sz)      g_sel++;
            if (btn == BTN_LEFT  && g_sel > 0)            g_sel--;
            if (btn == BTN_DOWN  && cr + 1 < rows_tot) {
                g_sel = (cr + 1) * COLS + cc;
                if (g_sel >= sz) g_sel = sz - 1;
            }
            if (btn == BTN_UP && cr > 0) {
                g_sel = (cr - 1) * COLS + cc;
                if (g_sel < 0) g_sel = 0;
            }

            // Game filter — L/R cycle through groups, index 0 is "all"
            if ((btn == BTN_L || btn == BTN_R) && g_groups.size() > 1) {
                int n = (int)g_groups.size();
                g_filter = (btn == BTN_R) ? (g_filter + 1) % n
                                          : (g_filter - 1 + n) % n;
                rebuild_view();
                sz = (int)g_view.size();
            }

            // Scroll follow
            cr = g_sel / COLS;
            if (cr < g_scroll)              g_scroll = cr;
            if (cr >= g_scroll + rows_vis)  g_scroll = cr - rows_vis + 1;
            if (g_scroll < 0)               g_scroll = 0;

            // Multi-select
            if (btn == BTN_X) {
                if (FileEntry *fe = cur_entry()) {
                    if (!fe->marked && (size_t)marked_count() >= MAX_SELECTED)
                        msg_show(MSG_FAIL, "Selection limit reached");
                    else
                        fe->marked = !fe->marked;
                }
            }
            if (btn == BTN_ZL && marked_count() > 0) {
                clear_marks();
                msg_show(MSG_OK, "Selection cleared", 90);
            }

            // Toggle photo / file send mode
            if (btn == BTN_ZR) {
                g_cfg.sendAsPhoto = !g_cfg.sendAsPhoto;
                cfg_save(g_cfg);
                msg_show(MSG_OK, g_cfg.sendAsPhoto ? "Sending as photo"
                                                   : "Sending as file", 90);
            }

            // Refresh
            if (btn == BTN_B) {
                rescan();
                sz = (int)g_view.size();
            }

            // Fullscreen preview
            FileEntry *pv = (btn == BTN_Y) ? cur_entry() : nullptr;
            if (pv) {
                SDL_Surface *full = img_load_scaled(pv->path.c_str(), 2000, 2000);
                if (full) {
                    SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, full);
                    SDL_FreeSurface(full);
                    if (tex) {
                        int tw, th;
                        SDL_QueryTexture(tex, nullptr, nullptr, &tw, &th);
                        double sc = fmin((double)SCREEN_W / tw, (double)SCREEN_H / th) * 0.96;
                        SDL_Rect dst{(SCREEN_W-(int)(tw*sc))/2, (SCREEN_H-(int)(th*sc))/2,
                                     (int)(tw*sc), (int)(th*sc)};
                        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
                        SDL_RenderClear(ren);
                        SDL_RenderCopy(ren, tex, nullptr, &dst);
                        // Filename overlay at bottom
                        const std::string &nm = pv->name;
                        int nw = (int)nm.size() * 8 + 20;
                        fill_rr(ren, (SCREEN_W-nw)/2, SCREEN_H-36, nw, 24, 6, 0x000000BB);
                        text(ren, (SCREEN_W-((int)nm.size()*8))/2, SCREEN_H-30,
                             nm.c_str(), C_TEXT);
                        text(ren, SCREEN_W/2-40, 10, "B / Y = close", C_TEXT_DIM);
                        SDL_RenderPresent(ren);
                        SDL_DestroyTexture(tex);
                        // Wait for button
                        bool done = false;
                        while (!done && appletMainLoop()) {
                            while (SDL_PollEvent(&ev))
                                if (ev.type == SDL_JOYBUTTONDOWN && ev.jbutton.which == 0 &&
                                    (ev.jbutton.button == BTN_B || ev.jbutton.button == BTN_Y ||
                                     ev.jbutton.button == BTN_PLUS))
                                    done = true;
                            SDL_Delay(16);
                        }
                    }
                }
            }

            // About screen
            if (btn == BTN_MINUS) {
                show_about(ren);
            }

            // Send — the marked screenshots, or just the one under the cursor
            if (btn == BTN_A) {
                std::vector<std::string> paths;
                for (auto &fe : g_files) if (fe.marked) paths.push_back(fe.path);
                bool from_marks = !paths.empty();
                if (paths.empty()) {
                    if (FileEntry *fe = cur_entry()) paths.push_back(fe->path);
                }
                if (paths.empty()) break;

                if (g_cfg.token.empty() || g_cfg.chatIds.empty()) {
                    msg_show(MSG_FAIL, "No config! Open web UI.");
                    break;
                }
                if (!g_ca_ok && !g_cfg.insecureTls) {
                    msg_show(MSG_FAIL, "No CA bundle - see README", 360);
                    break;
                }

                // Pick chat — ALL or a single one
                std::vector<std::string> ids;
                if (!chat_pick(ren, ids) || ids.empty()) break;

                // Caption via on-screen keyboard
                SwkbdConfig kbd; char cap[1024] = {};
                if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
                    swkbdConfigSetHeaderText(&kbd, "Add caption (or cancel for none)");
                    swkbdConfigSetStringLenMax(&kbd, 200);
                    swkbdConfigSetType(&kbd, SwkbdType_Normal);
                    if (R_FAILED(swkbdShow(&kbd, cap, sizeof(cap)))) cap[0] = 0;
                    swkbdClose(&kbd);
                }

                // Telegram takes at most TG_GROUP_MAX media per album message.
                size_t n_batches = (paths.size() + TG_GROUP_MAX - 1) / TG_GROUP_MAX;
                int total_steps = (int)(n_batches * ids.size());
                int step = 0, sent = 0, failed = 0;

                for (auto &cid : ids) {
                    for (size_t off = 0; off < paths.size(); off += TG_GROUP_MAX) {
                        size_t n = paths.size() - off;
                        if (n > TG_GROUP_MAX) n = TG_GROUP_MAX;
                        std::vector<std::string> chunk(paths.begin() + off,
                                                       paths.begin() + off + n);

                        char status[80];
                        snprintf(status, sizeof(status), "Sending %d of %d  (%d shots)",
                                 ++step, total_steps, (int)n);
                        msg_show(MSG_SENDING, status, 9999);
                        SDL_SetRenderDrawColor(ren, 0x1E, 0x1E, 0x2E, 255);
                        SDL_RenderClear(ren);
                        draw_topbar(ren); draw_grid(ren); draw_botbar(ren); msg_draw(ren);
                        SDL_RenderPresent(ren);

                        // The caption belongs on the first message only.
                        const char *capt = (off == 0 && cap[0]) ? cap : nullptr;
                        int ok = tg_send_batch(chunk, capt, cid.c_str(), g_cfg.sendAsPhoto);
                        if (ok == TG_OK) sent += (int)n; else failed += (int)n;
                    }
                }

                char r[64];
                if (failed == 0) {
                    if (from_marks) clear_marks();
                    snprintf(r, sizeof(r), "Sent %d to %d chat%s", sent,
                             (int)ids.size(), ids.size() > 1 ? "s" : "");
                    msg_show(MSG_OK, r);
                } else if (sent == 0) {
                    msg_show(MSG_FAIL, "Failed to send");
                } else {
                    snprintf(r, sizeof(r), "Sent %d, failed %d", sent, failed);
                    msg_show(MSG_FAIL, r);
                }
            }
        }

        // Render frame
        SDL_SetRenderDrawColor(ren, 0x1E, 0x1E, 0x2E, 255);
        SDL_RenderClear(ren);
        draw_topbar(ren);
        draw_grid(ren);
        draw_botbar(ren);
        msg_draw(ren);
        SDL_RenderPresent(ren);
    }

    // Cleanup
    if (g_ws_started) {
        g_ws_stop = true;
        threadWaitForExit(&g_ws_thread);
        threadClose(&g_ws_thread);
    }

    for (auto &fe : g_files) free_entry_tex(fe);
    txt_cache_clear();
    if (joy) SDL_JoystickClose(joy);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    IMG_Quit();
    SDL_Quit();
    curl_global_cleanup();
    romfsExit();
    socketExit();
    return 0;
}
