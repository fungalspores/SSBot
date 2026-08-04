// SSBot — Nintendo Switch Screenshot Bot
// Modern SDL2 UI + WiFi web config server + multi-chat support
//
// Web config: open http://<switch-ip>:7777 on any device in same WiFi
// Controls:  A=Send  Y=Preview  B=Refresh  PLUS=Exit
//            D-Pad=Navigate

#include <switch.h>
#include <SDL.h>
#include <SDL_image.h>
#include <SDL2/SDL2_gfxPrimitives.h>
#include <curl/curl.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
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
#include <algorithm>
#include <sstream>
#include <map>

// ─── Constants ────────────────────────────────────────────────────────────────

static const char *CONFIG_DIR      = "sdmc:/switch/ssbot/";
static const char *CONFIG_PATH     = "sdmc:/switch/ssbot/config.txt";
static const char *CONFIG_PATH_OLD = "sdmc:/switch/telegram-bot/config.txt";
static const char *ALBUM_DIR   = "sdmc:/emuMMC/RAW1/Nintendo/Album/";
static const char *API_BASE    = "https://api.telegram.org/bot";
static const int   WEB_PORT    = 7777;
static const int   MAX_FILES   = 512;

static const int SCREEN_W  = 1280;
static const int SCREEN_H  = 720;
static const int TOP_H     = 76;   // tall enough for 2x text
static const int BOT_H     = 48;   // tall enough for 2x text
static const int COLS      = 4;
static const int THUMB_W   = 264;
static const int THUMB_H   = 149;  // ~16:9
static const int GAP       = 14;
static const int CARD_R    = 10;
static const int GRID_Y    = TOP_H + 6;
static const int GRID_BOT  = SCREEN_H - BOT_H - 4;

// Joystick button IDs
enum { BTN_A=0, BTN_B=1, BTN_X=2, BTN_Y=3, BTN_PLUS=10, BTN_MINUS=11,
       BTN_LEFT=12, BTN_UP=13, BTN_RIGHT=14, BTN_DOWN=15 };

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
    C_ERROR      = 0xF38BA8FF,  // Red
    C_SHADOW     = 0x00000066,
    C_SEP        = 0xCBA6F722;  // Mauve dim separator

// Catppuccin hint button colors
static const Uint32
    C_BLUE    = 0x89B4FAFF,  // Blue
    C_TEAL    = 0x94E2D5FF,  // Teal
    C_OVERLAY = 0x9399B2FF;  // Overlay2

// ─── Config ───────────────────────────────────────────────────────────────────

struct Config {
    std::string            token;
    std::vector<std::string> chatIds;
};

static Config            g_cfg;
static std::atomic<bool> g_cfg_reload{false};

static std::string trim(std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
}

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
        if (k == "bot_token" && !v.empty()) c.token = v;
        else if (k == "chat_id" && !v.empty()) c.chatIds.push_back(v);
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

// ─── URL / form parsing ───────────────────────────────────────────────────────

static std::string url_decode(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int v = 0; sscanf(s.c_str() + i + 1, "%2x", &v);
            out += (char)v; i += 2;
        } else {
            out += (s[i] == '+') ? ' ' : s[i];
        }
    }
    return out;
}

static std::map<std::string, std::string> parse_form(const std::string &body) {
    std::map<std::string, std::string> m;
    std::istringstream ss(body);
    std::string token;
    while (std::getline(ss, token, '&')) {
        auto eq = token.find('=');
        if (eq == std::string::npos) continue;
        m[url_decode(token.substr(0, eq))] = url_decode(token.substr(eq + 1));
    }
    return m;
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
"label{display:block;font-size:11px;font-weight:600;color:#7070a0;"
"text-transform:uppercase;letter-spacing:.8px;margin-bottom:6px;margin-top:20px}"
"input,textarea{width:100%;padding:11px 14px;background:#0d0e1e;"
"border:1px solid #2a2b44;border-radius:10px;color:#e2e2f2;font-size:14px;"
"transition:border-color .15s}"
"input:focus,textarea:focus{outline:none;border-color:#4488ff}"
"textarea{resize:vertical;min-height:120px;font-family:monospace;font-size:13px;line-height:1.6}"
".hint{font-size:12px;color:#50508a;margin-top:6px}"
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
"<p class='sub'>Nintendo Switch → Telegram</p>"
"%%SAVED%%"
"<form method='POST' action='/save'>"
"<label>Bot Token</label>"
"<input type='text' name='bot_token' value='%%TOKEN%%' "
"placeholder='1234567890:ABCdefGHIjklmNO...' autocomplete='off'>"
"<label>Chat IDs</label>"
"<textarea name='chat_ids' placeholder='-1001234567890&#10;987654321'>%%CHATIDS%%</textarea>"
"<p class='hint'>One ID per line &bull; Use negative numbers for groups &amp; channels</p>"
"<button type='submit'>Save Config</button>"
"</form>"
"<div class='status'><div class='dot'></div>SSBot running on Switch</div>"
"</div></body></html>";

static void ws_reply(int fd, int code, const char *ct, const std::string &body) {
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n\r\n",
        code, code == 200 ? "OK" : "See Other", ct, body.size());
    send(fd, hdr, n, 0);
    if (!body.empty()) send(fd, body.c_str(), body.size(), 0);
}

static std::string build_html(bool saved) {
    Config cur = cfg_read_file();

    std::string chatids_str;
    for (auto &id : cur.chatIds) { chatids_str += id; chatids_str += '\n'; }
    if (!chatids_str.empty() && chatids_str.back() == '\n')
        chatids_str.pop_back();

    std::string saved_block;
    if (saved) saved_block = "<div class='saved'><span>✓</span> Config saved successfully!</div>";

    std::string html = HTML_PAGE;
    auto repl = [](std::string &s, const char *from, const std::string &to) {
        size_t p;
        while ((p = s.find(from)) != std::string::npos) s.replace(p, strlen(from), to);
    };
    repl(html, "%%SAVED%%",   saved_block);
    repl(html, "%%TOKEN%%",   cur.token);
    repl(html, "%%CHATIDS%%", chatids_str);
    return html;
}

static void ws_handle(int fd) {
    char buf[8192] = {};
    int len = recv(fd, buf, sizeof(buf) - 1, 0);
    if (len <= 0) return;

    std::string req(buf, len);
    bool is_post = req.substr(0, 5) == "POST ";
    bool saved   = false;

    if (is_post) {
        auto hend = req.find("\r\n\r\n");
        if (hend != std::string::npos) {
            std::string body = req.substr(hend + 4);
            auto params = parse_form(body);

            Config nc;
            nc.token = trim(params["bot_token"]);
            std::istringstream ss(params["chat_ids"]);
            std::string id;
            while (std::getline(ss, id)) {
                id = trim(id);
                if (!id.empty()) nc.chatIds.push_back(id);
            }
            cfg_save(nc);
            g_cfg_reload = true;

            const char *redir =
                "HTTP/1.1 303 See Other\r\nLocation: /?saved=1\r\nConnection: close\r\n\r\n";
            send(fd, redir, strlen(redir), 0);
            return;
        }
    }

    saved = (req.find("?saved=1") != std::string::npos ||
             req.find("/?saved=1") != std::string::npos);

    std::string html = build_html(saved);
    ws_reply(fd, 200, "text/html; charset=utf-8", html);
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
        ws_handle(client);
        close(client);
    }
    close(srv);
}

// ─── File scanning ────────────────────────────────────────────────────────────

struct FileEntry {
    std::string path, name;
    SDL_Surface *thumb = nullptr;
};

static std::vector<FileEntry> g_files;
static int g_sel = 0, g_scroll = 0;

static void scan_dir(const char *dp) {
    DIR *d = opendir(dp);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && (int)g_files.size() < MAX_FILES) {
        if (e->d_name[0] == '.') continue;
        std::string full = std::string(dp) + e->d_name;
        const char *ext  = strrchr(e->d_name, '.');
        bool is_img = ext && (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg") ||
                              !strcasecmp(ext, ".png") || !strcasecmp(ext, ".bmp"));
        if (is_img) {
            g_files.push_back({full, std::string(e->d_name), nullptr});
        } else {
            std::string sub = full + "/";
            DIR *td = opendir(sub.c_str());
            if (td) { closedir(td); scan_dir(sub.c_str()); }
        }
    }
    closedir(d);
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

static void ensure_thumb(int idx) {
    if (idx < 0 || idx >= (int)g_files.size()) return;
    if (g_files[idx].thumb) return;
    g_files[idx].thumb = img_load_scaled(g_files[idx].path.c_str(), THUMB_W * 2, THUMB_H * 2);
}

static void evict_thumbs(int center) {
    int lo = center - COLS * 5, hi = center + COLS * 5;
    for (int i = 0; i < (int)g_files.size(); i++) {
        if (i >= lo && i <= hi) continue;
        if (g_files[i].thumb) { SDL_FreeSurface(g_files[i].thumb); g_files[i].thumb = nullptr; }
    }
}

// ─── Telegram send ────────────────────────────────────────────────────────────

struct Buf { char *d = nullptr; size_t l = 0; };
static size_t wcb(void *p, size_t sz, size_t n, void *u) {
    Buf *b = (Buf *)u; size_t t = sz * n;
    b->d = (char *)realloc(b->d, b->l + t + 1);
    if (!b->d) return 0;
    memcpy(b->d + b->l, p, t); b->l += t; b->d[b->l] = 0;
    return t;
}

static int tg_send(const char *path, const char *caption, const char *chat_id) {
    CURL *c = curl_easy_init();
    if (!c) return -1;

    FILE *f = fopen(path, "rb");
    if (!f) { curl_easy_cleanup(c); return -1; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *data = (unsigned char *)malloc(sz);
    if (!data || fread(data, 1, sz, f) != (size_t)sz) {
        free(data); fclose(f); curl_easy_cleanup(c); return -1;
    }
    fclose(f);

    const char *fname = strrchr(path, '/');
    fname = fname ? fname + 1 : path;

    char url[1024];
    snprintf(url, sizeof(url), "%s%s/sendDocument", API_BASE, g_cfg.token.c_str());

    struct curl_httppost *post = nullptr, *last = nullptr;
    curl_formadd(&post, &last, CURLFORM_COPYNAME, "chat_id",
                 CURLFORM_COPYCONTENTS, chat_id, CURLFORM_END);
    curl_formadd(&post, &last, CURLFORM_COPYNAME, "document",
                 CURLFORM_BUFFER, fname,
                 CURLFORM_BUFFERPTR, data,
                 CURLFORM_BUFFERLENGTH, sz,
                 CURLFORM_CONTENTTYPE, "image/jpeg", CURLFORM_END);
    if (caption && *caption)
        curl_formadd(&post, &last, CURLFORM_COPYNAME, "caption",
                     CURLFORM_COPYCONTENTS, caption, CURLFORM_END);

    Buf resp{};
    curl_easy_setopt(c, CURLOPT_URL,           url);
    curl_easy_setopt(c, CURLOPT_HTTPPOST,       post);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION,  wcb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA,      &resp);
    curl_easy_setopt(c, CURLOPT_TIMEOUT,        60L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);

    CURLcode cr = curl_easy_perform(c);
    long http = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http);
    curl_formfree(post); curl_easy_cleanup(c);
    free(resp.d); free(data);
    return (cr == CURLE_OK && http == 200) ? 0 : -1;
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

// 2× scaled text using render-to-texture:
// 1. Redirect renderer to a small texture, draw text with stringColor
// 2. Restore renderer, draw the texture scaled 2×
static void text_big(SDL_Renderer *ren, int x, int y, const char *s, Uint32 col) {
    if (!s || !*s) return;
    int len = (int)strlen(s);
    int sw = len * 8, sh = 8;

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

    SDL_Rect dst = {x, y, sw * 2, sh * 2};
    SDL_RenderCopy(ren, rt, nullptr, &dst);
    SDL_DestroyTexture(rt);
}

// Truncate to fit in pixel_width (8px per char for SDL2_gfx font)
static std::string trunc_str(const std::string &s, int pixel_w) {
    int max_c = pixel_w / 8;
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

    int mw = 360, mh = 56;
    int mx = (SCREEN_W - mw) / 2, my = (SCREEN_H - mh) / 2;
    fill_rr(ren, mx, my, mw, mh, 12, bg);
    stroke_rr(ren, mx, my, mw, mh, 12, border);
    int tw = (int)g_msg.text.size() * 8;
    text_shadow(ren, mx + (mw - tw) / 2, my + (mh - 8) / 2, g_msg.text.c_str(), C_TEXT);
}

// ─── Chat picker dialog ───────────────────────────────────────────────────────

// Returns newline-separated list of chat IDs to send to, or "" if cancelled.
// If only one chat configured — returns it immediately without dialog.
static std::string chat_pick(SDL_Renderer *ren) {
    if (g_cfg.chatIds.empty()) return "";
    if (g_cfg.chatIds.size() == 1) return g_cfg.chatIds[0];

    // Items: 0 = ALL, 1..n = individual chats
    int n_chats = (int)g_cfg.chatIds.size();
    int n_items  = n_chats + 1; // +1 for ALL
    int picked   = 0;
    SDL_Event ev;

    while (appletMainLoop()) {
        while (SDL_PollEvent(&ev)) {
            if (ev.type != SDL_JOYBUTTONDOWN || ev.jbutton.which != 0) continue;
            int btn = ev.jbutton.button;
            if (btn == BTN_DOWN && picked + 1 < n_items) picked++;
            if (btn == BTN_UP   && picked > 0)           picked--;
            if (btn == BTN_A) {
                if (picked == 0) {
                    // ALL — join all IDs with newline
                    std::string all;
                    for (auto &id : g_cfg.chatIds) { all += id; all += '\n'; }
                    if (!all.empty()) all.pop_back();
                    return all;
                }
                return g_cfg.chatIds[picked - 1];
            }
            if (btn == BTN_B || btn == BTN_PLUS) return "";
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
    return "";
}

static std::string g_local_ip; // declared here so show_about() can use it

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
        int cw = 660, ch = 576;
        int cx = (SCREEN_W - cw) / 2;
        int cy = (SCREEN_H - ch) / 2;

        fill_rr(ren, cx, cy, cw, ch, 16, C_CARD);
        stroke_rr(ren, cx, cy, cw, ch, 16, C_BORDER_SEL & 0xFFFFFF88);

        int lx = cx + 28;
        int y  = cy + 20;

        // Title
        text_big(ren, lx, y, "SSBot  v2.0", C_ACCENT);            y += 26;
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
            {"A", "Send screenshot to Telegram", C_ACCENT},
            {"Y", "Fullscreen preview",          C_BLUE},
            {"B", "Refresh list",                C_TEAL},
            {"-", "About this app",              C_OVERLAY},
            {"+", "Exit",                        C_TEXT_DIM},
        };
        for (auto &c : ctrls) {
            int kw = (int)strlen(c.k) * 16 + 12;
            fill_rr(ren, lx, y,   kw, 20, 4, 0x000000FF);
            stroke_rr(ren, lx, y, kw, 20, 4, c.col);
            text_big(ren, lx + 6, y + 2, c.k, c.col);
            text(ren, lx + kw + 10, y + 6, c.v, C_TEXT);
            y += 25;
        }
        hlineColor(ren, cx + 20, cx + cw - 20, y, C_SEP);         y += 14;

        // Web config URL
        if (!g_local_ip.empty()) {
            char url[48];
            snprintf(url, sizeof(url), "%s:%d", g_local_ip.c_str(), WEB_PORT);
            text(ren, lx, y, "Configure via browser:", C_TEXT_DIM); y += 18;
            text_big(ren, lx, y, url, C_ACCENT);
        }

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

    // Two rows of 2x text fit in TOP_H=76: row1 y=12, row2 y=34 (gap 6px between)
    // Left: title
    text_big(ren, 20, 14, "SSBot", C_ACCENT);

    // Center: screenshot count (single line, vertically centered)
    char cnt[40];
    snprintf(cnt, sizeof(cnt), "%d screenshots", (int)g_files.size());
    int cw = (int)strlen(cnt) * 16;
    text_big(ren, (SCREEN_W - cw) / 2, 30, cnt, C_TEXT_DIM);

    // Right: two-line web config — label small, IP:port big
    if (!g_local_ip.empty()) {
        char ipport[40];
        snprintf(ipport, sizeof(ipport), "%s:%d", g_local_ip.c_str(), WEB_PORT);
        int ipw = (int)strlen(ipport) * 16;
        int ux  = SCREEN_W - ipw - 20;

        // "Web Config:" label (1x) on top
        const char *lbl = "Web Config:";
        text(ren, SCREEN_W - (int)strlen(lbl) * 8 - 20, 14, lbl, C_TEXT_DIM);

        // IP:port (2x) below with green dot
        filledCircleColor(ren, ux - 12, 42 + 4, 4, C_SUCCESS);
        text_big(ren, ux, 34, ipport, C_ACCENT);
    } else {
        text_big(ren, SCREEN_W - 144, 30, "No WiFi", C_ERROR);
    }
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

    hint("A",  "Send",    C_ACCENT);   // Mauve
    hint("Y",  "Preview", C_BLUE);    // Blue
    hint("B",  "Refresh", C_TEAL);    // Teal
    hint("-",  "About",   C_OVERLAY); // Overlay2
    hint("+",  "Exit",    C_TEXT_DIM);
}

static void draw_grid(SDL_Renderer *ren) {
    int gx = (SCREEN_W - (COLS * THUMB_W + (COLS - 1) * GAP)) / 2;
    int row_h     = THUMB_H + 20 + GAP;
    int rows_vis  = (GRID_BOT - GRID_Y) / row_h;
    if (rows_vis < 1) rows_vis = 1;

    int total = (int)g_files.size();
    for (int i = 0; i < COLS * rows_vis; i++) {
        int idx = g_scroll * COLS + i;
        if (idx >= total) break;
        int col = i % COLS, row = i / COLS;
        int x   = gx + col * (THUMB_W + GAP);
        int y   = GRID_Y + row * row_h;
        bool sel = idx == g_sel;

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

        // Thumbnail image
        ensure_thumb(idx);
        if (g_files[idx].thumb) {
            SDL_Surface *s = g_files[idx].thumb;
            double sc = fmin((double)(THUMB_W - 8) / s->w, (double)(THUMB_H - 6) / s->h);
            int tw = (int)(s->w * sc), th = (int)(s->h * sc);
            SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, s);
            if (tex) {
                SDL_Rect dst{x + (THUMB_W - tw) / 2, y + 3 + (THUMB_H - 6 - th) / 2, tw, th};
                SDL_RenderCopy(ren, tex, nullptr, &dst);
                SDL_DestroyTexture(tex);
            }
        } else {
            // Placeholder
            fill_rr(ren, x + 8, y + 8, THUMB_W - 16, THUMB_H - 12, 6, 0x12132200 | 0xFF);
            text(ren, x + THUMB_W / 2 - 4, y + THUMB_H / 2 - 4, "?", C_TEXT_DIM);
        }

        // Filename label under image
        std::string name = trunc_str(g_files[idx].name, THUMB_W - 8);
        int tx = x + (THUMB_W - (int)name.size() * 8) / 2;
        text(ren, tx, y + THUMB_H + 6, name.c_str(), sel ? C_TEXT : C_TEXT_DIM);
    }

    evict_thumbs(g_sel);
}

// ─── Main ────────────────────────────────────────────────────────────────────

int main(int argc, char *argv[]) {
    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_ALL);
    cfg_load();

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

    // Start web config server thread (cpu_id=-2 = same core as caller, always safe)
    if (R_SUCCEEDED(threadCreate(&g_ws_thread, web_server_func, nullptr, nullptr, 128 * 1024, 0x2D, -2))) {
        if (R_SUCCEEDED(threadStart(&g_ws_thread))) {
            g_ws_started = true;
        } else {
            threadClose(&g_ws_thread);
        }
    }

    // Initial scan
    scan_dir(ALBUM_DIR);
    std::reverse(g_files.begin(), g_files.end()); // newest first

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
            int sz  = (int)g_files.size();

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

            // Scroll follow
            cr = g_sel / COLS;
            if (cr < g_scroll)              g_scroll = cr;
            if (cr >= g_scroll + rows_vis)  g_scroll = cr - rows_vis + 1;
            if (g_scroll < 0)               g_scroll = 0;

            // Refresh
            if (btn == BTN_B) {
                for (auto &fe : g_files) { SDL_FreeSurface(fe.thumb); fe.thumb = nullptr; }
                g_files.clear(); g_sel = g_scroll = 0;
                scan_dir(ALBUM_DIR);
                std::reverse(g_files.begin(), g_files.end());
            }

            // Fullscreen preview
            if (btn == BTN_Y && g_sel < sz) {
                SDL_Surface *full = img_load_scaled(g_files[g_sel].path.c_str(), 2000, 2000);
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
                        const std::string &nm = g_files[g_sel].name;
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

            // Send
            if (btn == BTN_A && g_sel < sz) {
                if (g_cfg.token.empty() || g_cfg.chatIds.empty()) {
                    msg_show(MSG_FAIL, "No config! Open web UI.");
                    break;
                }

                // Pick chat — returns newline-separated IDs (or single ID, or "")
                std::string targets = chat_pick(ren);
                if (targets.empty()) break;

                // Caption via on-screen keyboard
                SwkbdConfig kbd; char cap[512] = {};
                if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
                    swkbdConfigSetHeaderText(&kbd, "Add caption (or cancel for none)");
                    swkbdConfigSetStringLenMax(&kbd, 200);
                    swkbdConfigSetType(&kbd, SwkbdType_Normal);
                    swkbdShow(&kbd, cap, sizeof(cap));
                    swkbdClose(&kbd);
                }

                // Split targets by newline → send to each
                std::vector<std::string> ids;
                std::istringstream ss(targets);
                std::string id;
                while (std::getline(ss, id)) if (!id.empty()) ids.push_back(id);

                int sent = 0, failed = 0;
                for (auto &cid : ids) {
                    char status[64];
                    snprintf(status, sizeof(status), "Sending... (%d/%d)", sent + failed + 1, (int)ids.size());
                    msg_show(MSG_SENDING, status, 9999);
                    SDL_SetRenderDrawColor(ren, 0x1E, 0x1E, 0x2E, 255);
                    SDL_RenderClear(ren);
                    draw_topbar(ren); draw_grid(ren); draw_botbar(ren); msg_draw(ren);
                    SDL_RenderPresent(ren);

                    int ok = tg_send(g_files[g_sel].path.c_str(), cap[0] ? cap : nullptr, cid.c_str());
                    if (ok == 0) sent++; else failed++;
                }

                if (failed == 0)
                    msg_show(MSG_OK,   ids.size() > 1 ? "Sent to all chats!" : "Sent!");
                else if (sent == 0)
                    msg_show(MSG_FAIL, "Failed to send");
                else {
                    char r[48]; snprintf(r, sizeof(r), "Sent %d, failed %d", sent, failed);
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

    for (auto &fe : g_files) { SDL_FreeSurface(fe.thumb); fe.thumb = nullptr; }
    if (joy) SDL_JoystickClose(joy);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    IMG_Quit();
    SDL_Quit();
    curl_global_cleanup();
    socketExit();
    return 0;
}
