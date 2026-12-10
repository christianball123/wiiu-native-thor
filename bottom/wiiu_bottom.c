/* wiiu-bottom: shows the Wii U GamePad's screen on the AYN Thor's bottom screen, with touch.
 *
 * Started by wiiu-run (Wii U Native for Linux) when a game starts:
 *   ArmadaOS (bottom screen running):  armada-run-bottom -- wiiu-bottom <map>
 *   Desktop / elsewhere:               wiiu-bottom <map>   (opens on the second monitor)
 *
 * Made from the Peanuts Native for Linux port's bottom-screen window (christianball123/peanuts-native-linux).
 *
 * In Game Mode the bottom screen is a separate Xwayland display that ArmadaLive normally owns.
 * Like the Eden Duo (Fritchii) helper, this window loads /armada-bottom-env, opens on that display
 * with the X11 driver and marks itself as the bottom layer's Steam game (STEAM_GAME and
 * GAMESCOPECTRL_BASELAYER_APPID), raising itself above ArmadaLive.  It claims the screen again
 * every couple of seconds in case ArmadaLive comes back to the front.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later (as the Peanuts port it comes from)
 */
#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "wnb_bottom.h"

#define LOG(...) do { fprintf(stderr, "wiiu-bottom: " __VA_ARGS__); fputc('\n', stderr); fflush(stderr); } while (0)

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

/* ---- ArmadaOS bottom display ---------------------------------------------------------------- */

static int armada_env_path(char *out, size_t n) {
    const char *o = getenv("WNB_BOTTOM_ENV");
    if (o && *o) { snprintf(out, n, "%s", o); return access(out, R_OK) == 0; }
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && *rt) { snprintf(out, n, "%s/armada-bottom-env", rt); if (access(out, R_OK) == 0) return 1; }
    snprintf(out, n, "/run/user/%u/armada-bottom-env", (unsigned)getuid());
    if (access(out, R_OK) == 0) return 1;
    snprintf(out, n, "/armada-bottom-env");
    return access(out, R_OK) == 0;
}

static int load_armada_env(void) {
    char path[512];
    if (!armada_env_path(path, sizeof path)) return 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        if (!l || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        if (!strncmp(key, "export ", 7)) key += 7;
        size_t vl = strlen(val);
        if (vl >= 2 && ((val[0] == '"' && val[vl - 1] == '"') || (val[0] == '\'' && val[vl - 1] == '\''))) {
            val[vl - 1] = 0; val++;
        }
        setenv(key, val, 1);
    }
    fclose(f);
    return 1;
}

/* libX11 is loaded at run time so the AppImage does not need it on Wayland-only setups. */
typedef struct _XDisplay XDisplay;
typedef unsigned long XID_t;
static struct {
    void *lib;
    XID_t (*InternAtom)(XDisplay *, const char *, int);
    int (*ChangeProperty)(XDisplay *, XID_t, XID_t, XID_t, int, int, const unsigned char *, int);
    int (*RaiseWindow)(XDisplay *, XID_t);
    int (*Flush)(XDisplay *);
} X;

static int load_x11(void) {
    X.lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!X.lib) { LOG("libX11.so.6 not found: %s", dlerror()); return 0; }
    X.InternAtom = (XID_t (*)(XDisplay *, const char *, int))dlsym(X.lib, "XInternAtom");
    X.ChangeProperty = (int (*)(XDisplay *, XID_t, XID_t, XID_t, int, int, const unsigned char *, int))dlsym(X.lib, "XChangeProperty");
    X.RaiseWindow = (int (*)(XDisplay *, XID_t))dlsym(X.lib, "XRaiseWindow");
    X.Flush = (int (*)(XDisplay *))dlsym(X.lib, "XFlush");
    return X.InternAtom && X.ChangeProperty && X.RaiseWindow && X.Flush;
}

/* The same Steam app id the Thor Eden Duo helper uses for the bottom layer. */
#define THOR_BOTTOM_APPID 852199u
#define XA_CARDINAL_ 6

static void claim_bottom(SDL_Window *win, int verbose) {
    if (!X.lib || strcmp(SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "", "x11")) return;
    SDL_PropertiesID p = SDL_GetWindowProperties(win);
    XDisplay *dpy = (XDisplay *)SDL_GetPointerProperty(p, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    XID_t xid = (XID_t)SDL_GetNumberProperty(p, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    if (!dpy || !xid) return;
    uint32_t appid = THOR_BOTTOM_APPID;
    XID_t steam = X.InternAtom(dpy, "STEAM_GAME", 0);
    XID_t base = X.InternAtom(dpy, "GAMESCOPECTRL_BASELAYER_APPID", 0);
    X.ChangeProperty(dpy, xid, steam, XA_CARDINAL_, 32, 0, (const unsigned char *)&appid, 1);
    if (base) X.ChangeProperty(dpy, xid, base, XA_CARDINAL_, 32, 0, (const unsigned char *)&appid, 1);
    X.RaiseWindow(dpy, xid);
    X.Flush(dpy);
    if (verbose) LOG("claimed the bottom screen (X window 0x%lx)", (unsigned long)xid);
}

/* ---- main ------------------------------------------------------------------------------------- */

/* ---- main ------------------------------------------------------------------------------------- */

static int env_int(const char *k, int def) {
    const char *v = getenv(k);
    return (v && *v) ? atoi(v) : def;
}

static SDL_DisplayID pick_display(int armada) {
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n);
    SDL_DisplayID pick = 0;
    if (!ids || n <= 0) { SDL_free(ids); return 0; }
    for (int i = 0; i < n; i++) {
        SDL_Rect b = {0};
        SDL_GetDisplayBounds(ids[i], &b);
        LOG("display %d: %s %dx%d at %d,%d", i, SDL_GetDisplayName(ids[i]) ? SDL_GetDisplayName(ids[i]) : "?", b.w, b.h, b.x, b.y);
    }
    int want = env_int("WNB_BOTTOM_DISPLAY", -1);
    if (want >= 0 && want < n) pick = ids[want];
    else if (armada) pick = ids[0];   /* the bottom Xwayland holds only the bottom screen */
    else if (n >= 2) {
        int game = env_int("WNB_GAME_DISPLAY", 0);
        if (game < 0 || game >= n) game = 0;
        /* Prefer the screen that is not the game's; among several, the smallest (the Thor's 3.9"). */
        long best = -1;
        for (int i = 0; i < n; i++) {
            if (i == game) continue;
            SDL_Rect b = {0};
            SDL_GetDisplayBounds(ids[i], &b);
            long area = (long)b.w * b.h;
            if (best < 0 || area < best) { best = area; pick = ids[i]; }
        }
    }
    SDL_free(ids);
    return pick;
}


/* The GamePad's picture, as big as fits, in the middle (frame_w x frame_h is 16:9; the bottom screen is not). */
static SDL_FRect fit_rect(int fw, int fh, int pw, int ph) {
    SDL_FRect r = {0, 0, (float)pw, (float)ph};
    if (fw <= 0 || fh <= 0 || pw <= 0 || ph <= 0) return r;
    float s = fminf((float)pw / fw, (float)ph / fh);
    r.w = fw * s; r.h = fh * s; r.x = (pw - r.w) * 0.5f; r.y = (ph - r.h) * 0.5f;
    return r;
}

/* where the picture goes: as big as fits, or (fill) the whole bottom screen */
static SDL_FRect place_rect(int fill, int fw, int fh, int pw, int ph) {
    if (fill) { SDL_FRect r = {0, 0, (float)pw, (float)ph}; return r; }
    return fit_rect(fw, fh, pw, ph);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <map>\n", argv[0]); return 2; }
    const char *map_path = argv[1];
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGHUP, on_signal);
    unsetenv("LD_PRELOAD");

    int fd = open(map_path, O_RDWR | O_CLOEXEC);
    if (fd < 0) { LOG("cannot open %s: %s", map_path, strerror(errno)); return 1; }
    void *map = mmap(NULL, WNB_MAP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (map == MAP_FAILED) { LOG("mmap failed: %s", strerror(errno)); return 1; }
    wnb_header *h = (wnb_header *)map;
    if (h->magic != WNB_MAGIC || h->version != WNB_VERSION) { LOG("bad map header"); return 1; }
    WNB_STORE32(&h->helper_pid, (uint32_t)getpid());
    pid_t host = (pid_t)h->host_pid;

    /* ArmadaOS: armada-run-bottom set the bottom screen's environment; it may be written just as we start. */
    int armada = env_int("WNB_ARMADA", 0);
    for (int i = 0; i < (armada ? 50 : 1); i++) {
        if (load_armada_env()) { if (getenv("DISPLAY") && *getenv("DISPLAY")) { armada = 1; break; } }
        if (armada) usleep(100000);
    }
    if (armada) {
        const char *d = getenv("DISPLAY");
        // WNB_BOTTOM_VIDEO: x11 (default; the window claims the bottom screen with gamescope's atoms, above ArmadaLive) or wayland
        const char *vid = getenv("WNB_BOTTOM_VIDEO");
        if (vid && !strcmp(vid, "wayland")) {
            if (!getenv("WAYLAND_DISPLAY") || !*getenv("WAYLAND_DISPLAY")) setenv("WAYLAND_DISPLAY", "gamescope-secondary", 1);
            setenv("SDL_VIDEODRIVER", "wayland,x11", 1);
        } else {
            if (!d || !*d) { LOG("the bottom screen has no DISPLAY; giving up"); return WNB_EXIT_NO_SCREEN; }
            setenv("SDL_VIDEODRIVER", "x11", 1);
        }
        load_x11();
        LOG("ArmadaOS bottom screen: DISPLAY=%s WAYLAND_DISPLAY=%s (%s)", d ? d : "-", getenv("WAYLAND_DISPLAY") ? getenv("WAYLAND_DISPLAY") : "-", vid && *vid ? vid : "x11");
    }
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_APP_NAME, "Wii U GamePad");
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) { LOG("SDL_Init: %s", SDL_GetError()); return 1; }
    if (!armada && !strcmp(SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "", "x11")) load_x11();

    SDL_DisplayID disp = pick_display(armada);
    if (!disp) { LOG("no second screen found"); SDL_Quit(); return WNB_EXIT_NO_SCREEN; }
    SDL_Rect b = {0};
    SDL_GetDisplayBounds(disp, &b);
    if (b.w <= 0 || b.h <= 0) { b.w = 1240; b.h = 1080; }

    SDL_PropertiesID cp = SDL_CreateProperties();
    SDL_SetStringProperty(cp, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "Wii U GamePad");
    SDL_SetNumberProperty(cp, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(disp));
    SDL_SetNumberProperty(cp, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(disp));
    SDL_SetNumberProperty(cp, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, b.w);
    SDL_SetNumberProperty(cp, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, b.h);
    SDL_SetBooleanProperty(cp, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);
    SDL_SetBooleanProperty(cp, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, !env_int("WNB_BOTTOM_WINDOWED", 0));
    SDL_SetBooleanProperty(cp, SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, armada ? true : false);
    SDL_Window *win = SDL_CreateWindowWithProperties(cp);
    SDL_DestroyProperties(cp);
    if (!win) { LOG("window: %s", SDL_GetError()); SDL_Quit(); return 1; }
    SDL_Renderer *ren = SDL_CreateRenderer(win, NULL);
    if (!ren) { LOG("renderer: %s", SDL_GetError()); SDL_DestroyWindow(win); SDL_Quit(); return 1; }
    SDL_SetRenderVSync(ren, 1);
    SDL_HideCursor();
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    SDL_RenderPresent(ren);
    if (armada) claim_bottom(win, 1);

    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(win, &pw, &ph);
    WNB_STORE32(&h->panel_w, (uint32_t)pw);
    WNB_STORE32(&h->panel_h, (uint32_t)ph);
    snprintf(h->where, sizeof h->where, "%s %s%s", SDL_GetCurrentVideoDriver(),
             armada ? (getenv("DISPLAY") ? getenv("DISPLAY") : "?") : (SDL_GetDisplayName(disp) ? SDL_GetDisplayName(disp) : "?"),
             armada ? " (ArmadaOS bottom screen)" : "");
    WNB_STORE32(&h->helper_ready, WNB_LOAD32(&h->helper_ready) + 1);
    LOG("window %dx%d on %s", pw, ph, h->where);

    /* AMOLED: dimmed after a while without a touch (WNB_BOTTOM_DIM_SECONDS, 0 = never); the first touch then only wakes it */
    const int dim_after_ms = env_int("WNB_BOTTOM_DIM_SECONDS", 180) * 1000;
    const float dim_level = 0.25f;
    Uint64 last_touch = SDL_GetTicks();
    int dimmed = 0, wake_touch_id = -1;

    SDL_Texture *tex = NULL;
    int tw = 0, th = 0, tbgra = -1;
    uint64_t shown_seq = 0;
    int need_draw = 0;
    unsigned tick = 0;
    int mouse_down = 0;
    SDL_FRect dst = fit_rect(1, 1, pw, ph);
    int fill = 0;

    while (!g_stop && !WNB_LOAD32(&h->quit)) {
        if (host > 0 && kill(host, 0) != 0 && errno == ESRCH) { LOG("the game has exited"); break; }

        int fill_now = WNB_LOAD32(&h->fill) ? 1 : 0;
        if (fill_now != fill) { fill = fill_now; dst = place_rect(fill, tw, th, pw, ph); need_draw = 1; }
        uint64_t seq = WNB_LOAD64(&h->frame_seq);
        if (seq && seq != shown_seq) {
            int w = (int)WNB_LOAD32(&h->frame_w), hh = (int)WNB_LOAD32(&h->frame_h), bgra = (int)WNB_LOAD32(&h->frame_bgra);
            if (w > 0 && hh > 0 && w <= WNB_MAX_W && hh <= WNB_MAX_H) {
                if (!tex || tw != w || th != hh || tbgra != bgra) {
                    if (tex) SDL_DestroyTexture(tex);
                    tex = SDL_CreateTexture(ren, bgra ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, w, hh);
                    if (tex) { SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR); SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE); }
                    tw = w; th = hh; tbgra = bgra;
                    dst = place_rect(fill, tw, th, pw, ph);
                }
                if (tex) SDL_UpdateTexture(tex, NULL, wnb_pixels(map, seq), w * 4);
                shown_seq = seq;
                need_draw = 1;
            }
        }
        if (!dimmed && dim_after_ms > 0 && SDL_GetTicks() - last_touch > (Uint64)dim_after_ms) { dimmed = 1; need_draw = 1; }
        if (need_draw) {
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            if (tex) {
                float m = dimmed ? dim_level : 1.0f;
                SDL_SetTextureColorModFloat(tex, m, m, m);
                SDL_RenderTexture(ren, tex, NULL, &dst);
            }
            SDL_RenderPresent(ren);
            WNB_STORE32(&h->shown_frames, WNB_LOAD32(&h->shown_frames) + 1);
            need_draw = 0;
        }

        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            wnb_touch t = {0};
            int have = 0;
            float x = 0, y = 0;
            switch (e.type) {
            case SDL_EVENT_QUIT: g_stop = 1; break;
            case SDL_EVENT_WINDOW_EXPOSED: need_draw = 1; break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                SDL_GetWindowSizeInPixels(win, &pw, &ph);
                WNB_STORE32(&h->panel_w, (uint32_t)pw);
                WNB_STORE32(&h->panel_h, (uint32_t)ph);
                dst = place_rect(fill, tw, th, pw, ph);
                need_draw = 1;
                break;
            case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED:
                if (e.tfinger.windowID && e.tfinger.windowID != SDL_GetWindowID(win)) break;
                t.id = (int32_t)(e.tfinger.fingerID & 0x3fffffff) + 1;
                x = e.tfinger.x * (float)pw; y = e.tfinger.y * (float)ph;
                t.down = (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_MOTION);
                have = 1;
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
                if (e.button.which == SDL_TOUCH_MOUSEID || e.button.button != SDL_BUTTON_LEFT) break;
                mouse_down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                { int ww = 0, wh = 0; SDL_GetWindowSize(win, &ww, &wh); if (ww <= 0 || wh <= 0) break;
                  x = e.button.x * pw / ww; y = e.button.y * ph / wh; }
                t.id = 0; t.down = mouse_down; have = 1;
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (e.motion.which == SDL_TOUCH_MOUSEID || !mouse_down) break;
                { int ww = 0, wh = 0; SDL_GetWindowSize(win, &ww, &wh); if (ww <= 0 || wh <= 0) break;
                  x = e.motion.x * pw / ww; y = e.motion.y * ph / wh; }
                t.id = 0; t.down = 1; have = 1;
                break;
            default: break;
            }
            if (!have) continue;
            last_touch = SDL_GetTicks();
            if (dimmed && t.down) { dimmed = 0; need_draw = 1; wake_touch_id = t.id; continue; }   /* a touch on the dimmed screen only wakes it */
            if (wake_touch_id == t.id) { if (!t.down) wake_touch_id = -1; continue; }
            /* from the panel's pixels to the GamePad frame's (outside the picture: its nearest edge) */
            if (tw <= 0 || th <= 0 || dst.w <= 0 || dst.h <= 0) continue;
            t.x = (x - dst.x) * tw / dst.w;
            t.y = (y - dst.y) * th / dst.h;
            if (t.x < 0) t.x = 0;
            if (t.y < 0) t.y = 0;
            if (t.x > tw - 1) t.x = (float)(tw - 1);
            if (t.y > th - 1) t.y = (float)(th - 1);
            static unsigned nt;
            if (nt < 5 || nt % 300 == 0) LOG("touch %u: %s at %.0f,%.0f of the %dx%d GamePad picture", nt, t.down ? "down" : "up", t.x, t.y, tw, th);
            nt++;
            uint32_t head = h->touch_head;
            h->touch[head % WNB_TOUCH_RING] = t;
            WNB_STORE32(&h->touch_head, head + 1);
        }

        if (armada && (++tick % 150) == 0) claim_bottom(win, 0);
        SDL_Delay(need_draw ? 1 : 4);
    }

    LOG("closing after %u frames", WNB_LOAD32(&h->shown_frames));
    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    WNB_STORE32(&h->helper_pid, 0);
    munmap(map, WNB_MAP_BYTES);
    return 0;
}
