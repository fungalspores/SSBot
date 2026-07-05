// C++ с SDL2 как в clock-for-switch — ленивая загрузка изображений
#include <switch.h>
#include <SDL.h>
#include <SDL_image.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <math.h>
#include <curl/curl.h>
#include <SDL2/SDL2_gfxPrimitives.h>
#include <algorithm>
#include <string>
#include <vector>

#define FILES_DIR "sdmc:/switch/telegram-bot/"
#define CONFIG_PATH FILES_DIR "config.txt"
#define SCREENSHOTS_DIR "sdmc:/emuMMC/RAW1/Nintendo/Album/"
#define API_BASE "https://api.telegram.org/bot"
#define MAX_FILES 512
#define THUMB_W 176
#define THUMB_H 120
#define COLS 4
#define SCREEN_W 1280
#define SCREEN_H 720

#define JOY_A     0
#define JOY_B     1
#define JOY_Y     3
#define JOY_PLUS  10
#define JOY_LEFT  12
#define JOY_UP    13
#define JOY_RIGHT 14
#define JOY_DOWN  15

static char g_token[512], g_chat_id[64];

struct FileEntry { std::string path, name; SDL_Surface *img; int img_w, img_h; };
static std::vector<FileEntry> g_files;
static int g_sel = 0, g_scroll = 0;

static SDL_Surface *load_jpeg_at_size(const char *path, int max_w, int max_h) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz < 2 || sz > 20*1024*1024) { fclose(f); return NULL; }
    unsigned char *buf = (unsigned char*)malloc(sz);
    if (!buf || fread(buf, 1, sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    if (buf[0] != 0xFF || buf[1] != 0xD8) { free(buf); return NULL; }

    SDL_RWops *rw = SDL_RWFromMem(buf, sz);
    if (!rw) { free(buf); return NULL; }
    SDL_Surface *img = IMG_Load_RW(rw, 0);
    if (rw) SDL_FreeRW(rw);
    if (!img) { free(buf); return NULL; }
    free(buf);

    // Scale down if needed
    if (img && (img->w > max_w || img->h > max_h)) {
        double s = fmin((double)max_w / img->w, (double)max_h / img->h);
        int nw = (int)(img->w * s), nh = (int)(img->h * s);
        SDL_Surface *scaled = SDL_CreateRGBSurface(0, nw, nh, img->format->BitsPerPixel,
                                                    img->format->Rmask, img->format->Gmask,
                                                    img->format->Bmask, img->format->Amask);
        if (scaled) {
            SDL_BlitScaled(img, NULL, scaled, NULL);
            SDL_FreeSurface(img);
            img = scaled;
        }
    }
    return img;
}

// Load thumb just for visible thumbnails
static void ensure_thumb_loaded(int idx) {
    if (idx < 0 || idx >= (int)g_files.size()) return;
    if (g_files[idx].img) return;
    g_files[idx].img = load_jpeg_at_size(g_files[idx].path.c_str(), THUMB_W*2, THUMB_H*2);
    if (g_files[idx].img) {
        g_files[idx].img_w = g_files[idx].img->w;
        g_files[idx].img_h = g_files[idx].img->h;
    }
}

static void unload_distant_thumbs(int center) {
    int keep_start = center - COLS*4;
    int keep_end = center + COLS*4;
    for (int i = 0; i < (int)g_files.size(); i++) {
        if (i >= keep_start && i <= keep_end) continue;
        if (g_files[i].img && g_files[i].img != (SDL_Surface*)-1) {
            SDL_FreeSurface(g_files[i].img);
            g_files[i].img = NULL;
        }
    }
}

static void scan_dir(const char *dp) {
    DIR *d = opendir(dp); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && g_files.size() < MAX_FILES) {
        if (e->d_name[0] == '.') continue;
        std::string full = std::string(dp) + e->d_name;
        const char *ext = strrchr(e->d_name, '.');
        if (ext) {
            if (strcasecmp(ext, ".jpg") && strcasecmp(ext, ".jpeg") &&
                strcasecmp(ext, ".png") && strcasecmp(ext, ".bmp")) ext = NULL;
        }
        if (ext) {
            FileEntry fe;
            fe.path = full; fe.name = e->d_name;
            fe.img = NULL; fe.img_w = 0; fe.img_h = 0;
            g_files.push_back(fe);
        } else {
            std::string sub = full + "/";
            DIR *td = opendir(sub.c_str());
            if (td) { closedir(td); scan_dir(sub.c_str()); }
        }
    }
    closedir(d);
}

typedef struct { char *d; size_t l; } Buf;
static size_t wcb(void *p, size_t sz, size_t n, void *u) {
    Buf *b = (Buf*)u; size_t t = sz * n;
    b->d = (char*)realloc(b->d, b->l + t + 1); if (!b->d) return 0;
    memcpy(b->d + b->l, p, t); b->l += t; b->d[b->l] = 0; return t;
}
static int send_file(const char *path, const char *caption) {
    CURL *c = curl_easy_init(); if (!c) return -1;
    FILE *f = fopen(path, "rb"); if (!f) { curl_easy_cleanup(c); return -1; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *d = (u8*)malloc(sz); if (!d) { fclose(f); curl_easy_cleanup(c); return -1; }
    fread(d, 1, sz, f); fclose(f);
    const char *fn = strrchr(path, '/'); fn = fn ? fn + 1 : path;
    char url[1024]; snprintf(url, sizeof(url), "%s%s/sendDocument", API_BASE, g_token);
    struct curl_httppost *p = NULL, *l = NULL;
    curl_formadd(&p, &l, CURLFORM_COPYNAME, "chat_id", CURLFORM_COPYCONTENTS, g_chat_id, CURLFORM_END);
    curl_formadd(&p, &l, CURLFORM_COPYNAME, "document", CURLFORM_BUFFER, fn, CURLFORM_BUFFERPTR, d, CURLFORM_BUFFERLENGTH, sz, CURLFORM_CONTENTTYPE, "image/jpeg", CURLFORM_END);
    if (caption && strlen(caption) > 0) curl_formadd(&p, &l, CURLFORM_COPYNAME, "caption", CURLFORM_COPYCONTENTS, caption, CURLFORM_END);
    Buf r = {0};
    curl_easy_setopt(c, CURLOPT_URL, url); curl_easy_setopt(c, CURLOPT_HTTPPOST, p);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wcb); curl_easy_setopt(c, CURLOPT_WRITEDATA, &r);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L); curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L); curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    CURLcode cr = curl_easy_perform(c); long http = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http);
    curl_formfree(p); curl_easy_cleanup(c); free(r.d); free(d);
    return (cr == CURLE_OK && http == 200) ? 0 : -1;
}

int main(int argc, char *argv[]) {
    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_ALL);

    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_JOYSTICK);
    IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG);

    SDL_Window *win = SDL_CreateWindow("SSBot", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                        SCREEN_W, SCREEN_H, SDL_WINDOW_SHOWN);
    if (!win) { curl_global_cleanup(); socketExit(); return 0; }
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) { SDL_DestroyWindow(win); curl_global_cleanup(); socketExit(); return 0; }

    SDL_JoystickEventState(SDL_ENABLE);
    SDL_Joystick *joy = SDL_JoystickOpen(0);

    // Config
    FILE *f = fopen(CONFIG_PATH, "r");
    if (f) { char line[512]; while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '='); if (!eq) continue; *eq = 0;
        char *k = line, *v = eq + 1;
        while (*k == ' ' || *k == '\t') k++; while (*v == ' ' || *v == '\t') v++;
        char *e = v + strlen(v) - 1; while (e > v && (*e == '\n' || *e == '\r' || *e == ' ')) *e-- = 0;
        if (strcmp(k, "bot_token") == 0) strncpy(g_token, v, sizeof(g_token)-1);
        if (strcmp(k, "chat_id") == 0) strncpy(g_chat_id, v, sizeof(g_chat_id)-1);
    } fclose(f); }

    if (g_token[0] && g_chat_id[0]) {
        scan_dir(SCREENSHOTS_DIR);
        std::reverse(g_files.begin(), g_files.end());

        int exit_req = 0;
        SDL_Event ev;

        while (!exit_req && appletMainLoop()) {
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_JOYBUTTONDOWN && ev.jbutton.which == 0) {
                    int btn = ev.jbutton.button;
                    if (btn == JOY_PLUS) exit_req = 1;
                    int sz = (int)g_files.size();
                    int tr = (sz + COLS - 1) / COLS;
                    int cr = g_sel / COLS, cc = g_sel % COLS;
                    int vr = SCREEN_H / (THUMB_H + 28);
                    if (btn == JOY_RIGHT && g_sel + 1 < sz) g_sel++;
                    if (btn == JOY_LEFT && g_sel > 0) g_sel--;
                    if (btn == JOY_DOWN && cr + 1 < tr) { g_sel = (cr+1)*COLS+cc; if (g_sel >= sz) g_sel = sz-1; }
                    if (btn == JOY_UP && cr > 0) { g_sel = (cr-1)*COLS+cc; if (g_sel < 0) g_sel = 0; }
                    cr = g_sel/COLS; if (cr < g_scroll) g_scroll = cr; if (cr >= g_scroll+vr) g_scroll = cr-vr+1; if (g_scroll < 0) g_scroll = 0;

                    if (btn == JOY_B) {
                        for (auto &fe : g_files) if (fe.img) SDL_FreeSurface(fe.img);
                        g_files.clear(); g_sel = 0; g_scroll = 0;
                        scan_dir(SCREENSHOTS_DIR);
                        std::reverse(g_files.begin(), g_files.end()); // newest first
                    }
                    if (btn == JOY_Y && g_sel < sz) {
                        SDL_Surface *full = load_jpeg_at_size(g_files[g_sel].path.c_str(), 2000, 2000);
                        if (full) {
                            SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, full);
                            if (tex) {
                                SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); SDL_RenderClear(ren);
                                // Scale to fit screen
                                double sc = fmin((double)SCREEN_W/full->w, (double)SCREEN_H/full->h) * 0.95;
                                int dw = (int)(full->w*sc), dh = (int)(full->h*sc);
                                SDL_Rect dst = {(SCREEN_W-dw)/2, (SCREEN_H-dh)/2, dw, dh};
                                SDL_RenderCopy(ren, tex, NULL, &dst);
                                SDL_RenderPresent(ren);
                                SDL_DestroyTexture(tex);
                                int pd = 0;
                                while (!pd && appletMainLoop()) {
                                    SDL_Event pe;
                                    while (SDL_PollEvent(&pe))
                                        if (pe.type == SDL_JOYBUTTONDOWN && pe.jbutton.which == 0 &&
                                            (pe.jbutton.button == JOY_B || pe.jbutton.button == JOY_PLUS)) pd = 1;
                                }
                            }
                            SDL_FreeSurface(full);
                        }
                    }
                    if (btn == JOY_A && g_sel < sz) {
                        SwkbdConfig k; char cap[512] = {0}; int hc = 0;
                        if (R_SUCCEEDED(swkbdCreate(&k, 0))) {
                            swkbdConfigSetHeaderText(&k, "Caption (cancel=none)");
                            swkbdConfigSetStringLenMax(&k, 200); swkbdConfigSetType(&k, SwkbdType_Normal);
                            if (R_SUCCEEDED(swkbdShow(&k, cap, sizeof(cap))) && strlen(cap) > 0) hc = 1;
                            swkbdClose(&k);
                        }
                        send_file(g_files[g_sel].path.c_str(), hc ? cap : NULL);
                    }
                }
            }

            SDL_SetRenderDrawColor(ren, 18, 18, 28, 255);
            SDL_RenderClear(ren);
            int gap = 10, gx = (SCREEN_W - (COLS * THUMB_W + (COLS-1)*gap)) / 2;
            int vr = SCREEN_H / (THUMB_H + 28); if (vr < 1) vr = 1;
            for (int i = 0; i < COLS*vr && (g_scroll*COLS+i) < (int)g_files.size(); i++) {
                int idx = g_scroll*COLS + i, col = i%COLS, row = i/COLS;
                int x = gx + col*(THUMB_W+gap), y = 10 + row*(THUMB_H+gap+16);
                ensure_thumb_loaded(idx);
                if (idx == g_sel) {
                    SDL_SetRenderDrawColor(ren, 0, 120, 255, 200);
                    SDL_Rect sel = {x-4, y-4, THUMB_W+8, THUMB_H+8};
                    SDL_RenderFillRect(ren, &sel);
                }
                if (g_files[idx].img) {
                    double s = fmin((double)THUMB_W/g_files[idx].img->w, (double)THUMB_H/g_files[idx].img->h);
                    int tw = (int)(g_files[idx].img->w*s), th = (int)(g_files[idx].img->h*s);
                    SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, g_files[idx].img);
                    if (tex) {
                        SDL_Rect dst = {x+(THUMB_W-tw)/2, y+(THUMB_H-th)/2, tw, th};
                        SDL_RenderCopy(ren, tex, NULL, &dst);
                        SDL_DestroyTexture(tex);
                    }
                }
            }
            unload_distant_thumbs(g_sel);
            // Status bar
            SDL_SetRenderDrawColor(ren, 0, 40, 0, 220);
            SDL_Rect sbar = {0, SCREEN_H-28, SCREEN_W, 28};
            SDL_RenderFillRect(ren, &sbar);
            char status[128]; snprintf(status, sizeof(status), "A:send  Y:preview  B:refresh  +:exit  [%d]", (int)g_files.size());
            stringColor(ren, 8, SCREEN_H-20, status, 0xFFCCCCCC);
            stringColor(ren, SCREEN_W-240, SCREEN_H-20, "Telegram: @fspores", 0xFF888888);
            SDL_RenderPresent(ren);
            SDL_Delay(16);
        }
    }

    for (auto &fe : g_files) if (fe.img) SDL_FreeSurface(fe.img);
    if (joy) SDL_JoystickClose(joy);
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    IMG_Quit(); SDL_Quit();

    curl_global_cleanup(); socketExit();
    return 0;
}
