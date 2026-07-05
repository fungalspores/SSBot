// Screenshot Bot — текстовая версия (без превью)
// libnx console + curl. Никаких картинок, никакого SDL/JPEG.
#include <switch.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <curl/curl.h>
#include <math.h>
#include "stb_image.h"

#define FILES_DIR "sdmc:/switch/telegram-bot/"
#define CONFIG_PATH FILES_DIR "config.txt"
#define RECENT_PATH FILES_DIR "recent_ids.txt"
#define SCREENSHOTS_DIR "sdmc:/emuMMC/RAW1/Nintendo/Album/"
#define API_BASE "https://api.telegram.org/bot"
#define MAX_FILES 512
#define MAX_RECENT 10

static char g_token[512], g_chat_id[64];
static char g_recent_ids[MAX_RECENT][64];
static int g_recent_count = 0;
static PadState g_pad;
static Framebuffer *g_fb = NULL;
static u32 *g_fbuf = NULL;
#define FB_W 1280
#define FB_H 720

static void show_info(const char *path) {
    if (!g_fbuf) return;
    // Load JPEG from file into memory, decode with stb_image
    int w = 0, h = 0, n = 0;
    unsigned char *pixels = NULL;
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        if (sz > 0 && sz < 10*1024*1024) {
            unsigned char *buf = (unsigned char*)malloc(sz);
            if (buf && fread(buf, 1, sz, f) == (size_t)sz) {
                pixels = stbi_load_from_memory(buf, sz, &w, &h, &n, 3);
            }
            free(buf);
        }
        fclose(f);
    }
    // Render
    for (int i = 0; i < FB_W * FB_H; i++) g_fbuf[i] = 0xFF000000;
    if (pixels && w > 0 && h > 0) {
        double s = fmin((double)FB_W / w, (double)FB_H / h) * 0.92;
        int dw = (int)(w * s), dh = (int)(h * s);
        int dx = (FB_W - dw) / 2, dy = (FB_H - dh) / 2;
        for (int r = 0; r < dh; r++) {
            int sy = r * h / dh;
            for (int c = 0; c < dw; c++) {
                int sx = c * w / dw;
                int si = (sy * w + sx) * 3;
                g_fbuf[(dy + r) * FB_W + (dx + c)] = 0xFF000000 | (pixels[si] << 16) | (pixels[si+1] << 8) | pixels[si+2];
            }
        }
        stbi_image_free(pixels);
    }
    u32 stride; u32 *fbp = (u32*)framebufferBegin(g_fb, &stride);
    for (int y = 0; y < FB_H; y++) memcpy((u8*)fbp + y * stride, (u8*)g_fbuf + y * FB_W * 4, FB_W * 4);
    framebufferEnd(g_fb);
}

static char g_files[MAX_FILES][1024];
static int g_fcount = 0, g_sel = 0, g_scroll = 0;

static void scan_dir(const char *dp) {
    DIR *d = opendir(dp); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && g_fcount < MAX_FILES) {
        if (e->d_name[0] == '.') continue;
        char full[1024]; snprintf(full, sizeof(full), "%s%s", dp, e->d_name);
        const char *ext = strrchr(e->d_name, '.');
        if (ext) {
            if (strcasecmp(ext, ".jpg") && strcasecmp(ext, ".jpeg") && strcasecmp(ext, ".png") && strcasecmp(ext, ".bmp")) ext = NULL;
        }
        if (ext) {
            snprintf(g_files[g_fcount], sizeof(g_files[g_fcount]), "%s", full);
            g_fcount++;
        } else {
            char sub[1100]; snprintf(sub, sizeof(sub), "%s/", full);
            DIR *td = opendir(sub); if (td) { closedir(td); scan_dir(sub); }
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
static int send_file(const char *path, const char *caption, const char *chat_id) {
    CURL *c = curl_easy_init(); if (!c) return -1;
    FILE *f = fopen(path, "rb"); if (!f) { curl_easy_cleanup(c); return -1; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *d = (u8*)malloc(sz); if (!d) { fclose(f); curl_easy_cleanup(c); return -1; }
    if (fread(d, 1, sz, f) != (size_t)sz) { free(d); fclose(f); curl_easy_cleanup(c); return -1; }
    fclose(f);
    const char *fn = strrchr(path, '/'); fn = fn ? fn + 1 : path;
    char url[1024]; snprintf(url, sizeof(url), "%s%s/sendDocument", API_BASE, g_token);
    struct curl_httppost *p = NULL, *l = NULL;
    curl_formadd(&p, &l, CURLFORM_COPYNAME, "chat_id", CURLFORM_COPYCONTENTS, chat_id ? chat_id : g_chat_id, CURLFORM_END);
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

static void load_recent(void) {
    FILE *f = fopen(RECENT_PATH, "r"); if (!f) return; char line[128];
    while (fgets(line, sizeof(line), f) && g_recent_count < MAX_RECENT) {
        char *e = line + strlen(line) - 1; while (e > line && (*e == '\n' || *e == '\r' || *e == ' ')) *e-- = 0;
        if (strlen(line) > 0) strncpy(g_recent_ids[g_recent_count++], line, 63);
    } fclose(f);
}
static void save_recent(const char *id) {
    int f = -1; for (int i = 0; i < g_recent_count; i++) if (strcmp(g_recent_ids[i], id) == 0) { f = i; break; }
    if (f == 0) return; char t[64];
    if (f > 0) { strncpy(t, g_recent_ids[f], 63); memmove(&g_recent_ids[1], &g_recent_ids[0], f * 64); strncpy(g_recent_ids[0], t, 63); }
    else { memmove(&g_recent_ids[1], &g_recent_ids[0], (g_recent_count < MAX_RECENT ? g_recent_count : MAX_RECENT - 1) * 64); strncpy(g_recent_ids[0], id, 63); if (g_recent_count < MAX_RECENT) g_recent_count++; }
    FILE *ff = fopen(RECENT_PATH, "w"); if (!ff) return; for (int i = 0; i < g_recent_count; i++) fprintf(ff, "%s\n", g_recent_ids[i]); fclose(ff);
}

static int pick_chat_id(char *out, int osz) {
    consoleClear();
    printf("\x1b[32mSend to:\x1b[0m\n\n");
    for (int i = 0; i < g_recent_count; i++) printf("  %d. %s\n", i + 1, g_recent_ids[i]);
    printf("\n  \x1b[33mn=new 0=cancel\x1b[0m\n\n"); consoleUpdate(NULL);
    SwkbdConfig k; char r[64] = {0};
    if (R_FAILED(swkbdCreate(&k, 0))) { out[0] = 0; return 0; }
    swkbdConfigSetHeaderText(&k, "Enter number or 'n'"); swkbdConfigSetStringLenMax(&k, 30); swkbdConfigSetType(&k, SwkbdType_Normal);
    if (R_SUCCEEDED(swkbdShow(&k, r, sizeof(r))) && strlen(r) > 0) {
        if (r[0] == '0') { swkbdClose(&k); out[0] = 0; return 0; }
        if (r[0] == 'n') {
            swkbdClose(&k); SwkbdConfig k2; char nid[64] = {0};
            if (R_FAILED(swkbdCreate(&k2, 0))) { out[0] = 0; return 0; }
            swkbdConfigSetHeaderText(&k2, "New chat ID"); swkbdConfigSetStringLenMax(&k2, 30); swkbdConfigSetType(&k2, SwkbdType_Normal);
            int ok = R_SUCCEEDED(swkbdShow(&k2, nid, sizeof(nid))) && strlen(nid) > 0; swkbdClose(&k2);
            if (ok) { strncpy(out, nid, osz - 1); return 1; } out[0] = 0; return 0;
        }
        int n = atoi(r); if (n >= 1 && n <= g_recent_count) { strncpy(out, g_recent_ids[n - 1], osz - 1); swkbdClose(&k); return 1; }
        strncpy(out, r, osz - 1); swkbdClose(&k); return 1;
    }
    swkbdClose(&k); out[0] = 0; return 0;
}

int main(int argc, char *argv[]) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);
    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_ALL);

    FILE *f = fopen(CONFIG_PATH, "r");
    if (f) { char line[512]; while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '='); if (!eq) continue; *eq = 0;
        char *k = line, *v = eq + 1; while (*k == ' ' || *k == '\t') k++; while (*v == ' ' || *v == '\t') v++;
        char *e = v + strlen(v) - 1; while (e > v && (*e == '\n' || *e == '\r' || *e == ' ')) *e-- = 0;
        if (strcmp(k, "bot_token") == 0) strncpy(g_token, v, sizeof(g_token) - 1);
        if (strcmp(k, "chat_id") == 0) strncpy(g_chat_id, v, sizeof(g_chat_id) - 1);
    } fclose(f); }
    if (!g_token[0] || !g_chat_id[0]) { printf("No config\n"); consoleUpdate(NULL); svcSleepThread(3000000000LL); goto exit; }

    load_recent();
    g_fcount = 0; scan_dir(SCREENSHOTS_DIR);
    
    // Framebuffer for info display
    Framebuffer fb;
    g_fb = &fb;
    framebufferCreate(&fb, nwindowGetDefault(), FB_W, FB_H, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&fb);
    g_fbuf = (u32*)malloc(FB_W * FB_H * 4);
    
    printf("Found %d files. A=send B=refresh Y=preview PLUS=exit\n", g_fcount);
    consoleUpdate(NULL);

    while (appletMainLoop()) {
        padUpdate(&g_pad); u64 kd = padGetButtonsDown(&g_pad);
        if (kd & HidNpadButton_Plus) break;
        int vis = 18;
        if (kd & HidNpadButton_Down && g_sel < g_fcount - 1) g_sel++;
        if (kd & HidNpadButton_Up && g_sel > 0) g_sel--;
        if (kd & HidNpadButton_Right) g_sel += vis; if (g_sel >= g_fcount) g_sel = g_fcount - 1;
        if (kd & HidNpadButton_Left) g_sel -= vis; if (g_sel < 0) g_sel = 0;
        if (g_sel < g_scroll) g_scroll = g_sel; if (g_sel >= g_scroll + vis) g_scroll = g_sel - vis + 1; if (g_scroll < 0) g_scroll = 0;

        if (kd & HidNpadButton_B) { g_fcount = 0; g_sel = 0; g_scroll = 0; scan_dir(SCREENSHOTS_DIR); }
        
        // Info with Y (no JPEG decode — just shows black screen with filename info)
        if ((kd & HidNpadButton_Y) && g_sel < g_fcount) {
            show_info(g_files[g_sel]);
            while (appletMainLoop()) {
                padUpdate(&g_pad);
                if (padGetButtonsDown(&g_pad) & (HidNpadButton_B | HidNpadButton_Plus)) break;
                svcSleepThread(33333333);
            }
        }
        
        if (kd & HidNpadButton_A && g_sel < g_fcount) {
            SwkbdConfig k; char cap[512] = {0}; int hc = 0;
            if (R_SUCCEEDED(swkbdCreate(&k, 0))) {
                swkbdConfigSetHeaderText(&k, "Caption (cancel=none)");
                swkbdConfigSetStringLenMax(&k, 200);
                swkbdConfigSetType(&k, SwkbdType_Normal);
                if (R_SUCCEEDED(swkbdShow(&k, cap, sizeof(cap))) && strlen(cap) > 0) hc = 1;
                swkbdClose(&k);
            }
            consoleClear();
            printf("Sending %s...\n", strrchr(g_files[g_sel], '/') ? strrchr(g_files[g_sel], '/') + 1 : g_files[g_sel]);
            if (hc) printf("Caption: %s\n", cap);
            consoleUpdate(NULL);
            if (send_file(g_files[g_sel], hc ? cap : NULL, NULL) == 0) {
                printf("DONE\n");
            } else {
                printf("FAILED\n");
            }
            consoleUpdate(NULL);
            svcSleepThread(1500000000LL);
        }

        consoleClear();
        printf("\x1b[32m=== Screenshot Bot ===\x1b[0m  %d files\n\n", g_fcount);
        for (int i = g_scroll; i < g_scroll + vis && i < g_fcount; i++) {
            const char *name = strrchr(g_files[i], '/'); name = name ? name + 1 : g_files[i];
            printf("%s %s\n", i == g_sel ? "\x1b[33m>\x1b[0m" : " ", name);
        }
        printf("\n\x1b[33mA=send B=refresh PLUS=exit\x1b[0m\n");
        consoleUpdate(NULL);
        svcSleepThread(33333333);
    }

exit:
    free(g_fbuf); if(g_fb)framebufferClose(g_fb);
    curl_global_cleanup(); socketExit(); consoleExit(NULL);
    return 0;
}
