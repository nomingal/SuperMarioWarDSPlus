// Host (Linux, 32 bit) implementation of the DS platform layer, for testing the
// port without a DS: deterministic 60 Hz virtual time, scripted button input,
// screenshots of the 256x192 frame buffer and heap usage reports.
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <vector>
#include <algorithm>
#include <string>
#include "SDL.h"
#include "SDL_mixer.h"
#include "ds_port.h"

int g_ds_frames = 0;
extern "C" size_t DS_PixelPeak(void);
extern "C" void DS_DumpPixels(void);
extern "C" const char *DS_PeakText(void);
extern "C" size_t DS_PixelFallbackLive(void);
extern "C" size_t DS_PixelLive(void);
void DS_DumpPixelsWrap() { DS_DumpPixels(); }

// DS budget: 4 MB minus the ARM9 binary (text+data+bss) and stack
static size_t s_budget = 0;
static size_t s_peak = 0;
static size_t s_nonpixel_peak = 0;

#ifdef __SANITIZE_ADDRESS__
extern "C" size_t __sanitizer_get_current_allocated_bytes(void);
#else
// DS-like accounting: newlib's malloc takes everything from one sbrk heap, so
// what matters is how far the heap extends (arena), fragmentation included
static size_t __sanitizer_get_current_allocated_bytes(void) { struct mallinfo2 mi = mallinfo2(); return mi.arena + mi.hblkhd; }
#endif
static size_t heap_used(void)
{
    return __sanitizer_get_current_allocated_bytes();
}

// same layout as the DS: [0]=[1] background (bank B), [2]=[3] front layer
// (bank D, followed by E for the world map surface)
// banks A, B, C (main BG, contiguous) and D, E (LCD, contiguous) as on the DS
static Uint16 s_bg_banks[3 * 64 * 1024];   // A 0..128K, B 128K.., C 256K..
static Uint16 s_lcd_banks[112 * 1024];     // D 0..128K, E 128K..192K, F, G ..224K
#define BANK_A (s_bg_banks)
#define BANK_B (s_bg_banks + 64 * 1024)
#define BANK_C (s_bg_banks + 128 * 1024)
#define BANK_D (s_lcd_banks)
#define BANK_E (s_lcd_banks + 64 * 1024)
extern "C" void *DS_VRAMSlot(int slot) { return slot == 0 || slot == 1 ? (void *)BANK_B : slot == 2 || slot == 3 ? (void *)BANK_D : NULL; }
extern "C" void *DS_WorldBackBuffer(void) { return (Uint8 *)BANK_B + 0x28000; }
extern "C" void *DS_WorldVRAM(int i, size_t *bytes)
{
    if (i == 0) { *bytes = 256 * 1024; return BANK_B; }
    if (i == 1) { *bytes = 192 * 1024; return BANK_D; }
    *bytes = 0;
    return NULL;
}
// what the hardware would show (for screenshots)
static Uint16 *s_shown = NULL;
static SDL_Surface *s_shown_bg = NULL;
static int s_shown_bgx = 0, s_shown_bgy = 0;

extern "C" void DS_SetStage(const char *) {}

extern "C" Uint32 SDL_GetTicks(void) { return (Uint32)((Uint64)g_ds_frames * 1000 / 60); }
extern "C" void SDL_Delay(Uint32) {}

extern "C" size_t DS_FreeMem(void)
{
    size_t u = heap_used();
    return u > s_budget ? 0 : s_budget - u;
}

extern "C" void DS_ReportOOM(int bytes)
{
    printf("OOM %d bytes\n", bytes);
}

extern "C" void DS_Status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

extern "C" int SDL_Init(Uint32) { return 0; }
extern "C" void DS_VideoInit(void) { DS_ScreenSetBuffers(BANK_A, BANK_C); }
extern "C" void *DS_AnimPageVRAM(size_t *bytes) { *bytes = 96 * 1024; return BANK_E; }
extern "C" void DS_ShowBuffer(void *fb) { s_shown = (Uint16 *)fb; s_shown_bg = NULL; }
extern "C" int SDL_InitSubSystem(Uint32) { return 0; }
extern "C" void SDL_QuitSubSystem(Uint32) {}
extern "C" void SDL_Quit(void) {}
static SDL_version s_ver = {1, 2, 15};
extern "C" const SDL_version *SDL_Linked_Version(void) { return &s_ver; }
extern "C" const SDL_version *IMG_Linked_Version(void) { return &s_ver; }
extern "C" int IMG_Init(int f) { return f; }
extern "C" void IMG_Quit(void) {}

// ---------------------------------------------------------------------------
// scripted input
// ---------------------------------------------------------------------------
#define EVQ 64
static SDL_Event s_queue[EVQ];
static int s_qhead = 0, s_qtail = 0;
static Uint8 s_keystate[SDLK_LAST];

static void push_key(int type, int sym)
{
    int next = (s_qtail + 1) % EVQ;
    if (next == s_qhead) return;
    SDL_Event &e = s_queue[s_qtail];
    memset(&e, 0, sizeof(e));
    e.type = (Uint8)type;
    e.key.type = (Uint8)type;
    e.key.keysym.sym = (SDLKey)sym;
    s_qtail = next;
    s_keystate[sym] = type == SDL_KEYDOWN;
}

extern "C" int SDL_PollEvent(SDL_Event *event)
{
    if (s_qhead == s_qtail) return 0;
    if (event) *event = s_queue[s_qhead];
    s_qhead = (s_qhead + 1) % EVQ;
    return 1;
}
static void script_tick(SDL_Surface *screen);
// like the DS (which polls the buttons every vblank while waiting): the
// script advances one frame at a time until an event arrives
extern "C" int SDL_WaitEvent(SDL_Event *event)
{
    while (s_qhead == s_qtail) {
        g_ds_frames++;
        script_tick(DS_GetScreen());
    }
    return SDL_PollEvent(event);
}
extern "C" Uint8 *SDL_GetKeyState(int *n) { if (n) *n = SDLK_LAST; return s_keystate; }
extern "C" SDLMod SDL_GetModState(void) { return KMOD_NONE; }
extern "C" int SDL_NumJoysticks(void) { return 0; }
extern "C" SDL_Joystick *SDL_JoystickOpen(int) { return NULL; }
extern "C" void SDL_JoystickClose(SDL_Joystick *) {}
extern "C" int SDL_JoystickEventState(int) { return 0; }
extern "C" const char *SDL_JoystickName(int) { return "DS"; }

struct Cmd { std::string op, arg; int n; };
static std::vector<Cmd> s_script;
static size_t s_pc = 0;
static int s_wait = 0;
static unsigned s_held = 0;

static const struct { const char *name; int sym; } s_names[] = {
    {"A", DSKEY_A}, {"B", DSKEY_B}, {"X", DSKEY_X}, {"Y", DSKEY_Y}, {"L", DSKEY_L}, {"R", DSKEY_R},
    {"START", DSKEY_START}, {"SELECT", DSKEY_SELECT}, {"UP", DSKEY_UP}, {"DOWN", DSKEY_DOWN},
    {"LEFT", DSKEY_LEFT}, {"RIGHT", DSKEY_RIGHT}};

static unsigned parse_keys(const std::string &s)
{
    unsigned m = 0;
    size_t p = 0;
    while (p <= s.size()) {
        size_t q = s.find('+', p);
        if (q == std::string::npos) q = s.size();
        std::string t = s.substr(p, q - p);
        for (unsigned i = 0; i < 12; i++) if (t == s_names[i].name) m |= 1u << i;
        p = q + 1;
    }
    return m;
}

static void set_held(unsigned m)
{
    for (unsigned i = 0; i < 12; i++) {
        bool was = s_held & (1u << i), now = m & (1u << i);
        if (now && !was) push_key(SDL_KEYDOWN, s_names[i].sym);
        if (!now && was) push_key(SDL_KEYUP, s_names[i].sym);
    }
    s_held = m;
}

static void save_shot(SDL_Surface *screen, const char *file)
{
    FILE *f = fopen(file, "wb");
    if (!f) return;
    fprintf(f, "P6\n256 192\n255\n");
    for (int y = 0; y < 192; y++) {
        Uint16 *row = s_shown ? s_shown + y * 256 : (Uint16 *)((Uint8 *)screen->pixels + y * screen->pitch);
        for (int x = 0; x < 256; x++) {
            Uint16 p = row[x];
            if (!(p & 0x8000)) { // transparent overlay pixel: hardware background
                int bx = x - s_shown_bgx, by = y - s_shown_bgy;
                p = 0;
                if (s_shown_bg && bx >= 0 && bx < 256 && by >= 0 && by < 192)
                    p = ((Uint16 *)((Uint8 *)s_shown_bg->pixels + by * s_shown_bg->pitch))[bx];
            }
            Uint8 rgb[3] = {(Uint8)((p & 31) << 3), (Uint8)(((p >> 5) & 31) << 3), (Uint8)(((p >> 10) & 31) << 3)};
            fwrite(rgb, 3, 1, f);
        }
    }
    fclose(f);
    printf("[frame %d] shot %s heap %zuK peak %zuK free %zuK\n", g_ds_frames, file,
           heap_used() / 1024, s_peak / 1024, DS_FreeMem() / 1024);
}

#include <x86intrin.h>
#include <valgrind/callgrind.h>
static unsigned long long s_tsc_last = 0;
unsigned g_stat_px_screen, g_stat_px_other, g_stat_px_clear, g_stat_blits;
static std::vector<std::pair<unsigned long long, int>> s_frame_cost;
static void report_frames(void)
{
    if (s_frame_cost.size() < 10) return;
    std::vector<std::pair<unsigned long long, int>> v = s_frame_cost;
    std::sort(v.begin(), v.end());
    unsigned long long med = v[v.size() / 2].first;
    printf("frame cost median %llu\n", med);
    for (size_t i = v.size(); i > 0 && i > v.size() - 15; i--)
        printf("  frame %d: %.2fx median\n", v[i - 1].second, (double)v[i - 1].first / med);
}

static bool s_host_skip_allowed = false, s_host_skipping = false;
extern "C" void DS_SetFrameSkip(bool allowed)
{
    s_host_skip_allowed = allowed;
    if (s_host_skipping) { s_host_skipping = false; DS_SetNoDraw(false); }
}

// the DS leaves to the loader; the tests keep running
extern "C" void DS_ExitToLoader(void)
{
    printf("[frame %d] exit to loader\n", g_ds_frames);
}

extern "C" void DS_Present(SDL_Surface *screen)
{
    bool was_skipped = s_host_skipping;
    if (s_host_skipping) { s_host_skipping = false; DS_SetNoDraw(false); }
    // SMW_FORCESKIP=n: skip the drawing of every n-th game frame (test)
    if (s_host_skip_allowed && getenv("SMW_FORCESKIP") && (g_ds_frames % atoi(getenv("SMW_FORCESKIP"))) == 0) {
        s_host_skipping = true;
        DS_SetNoDraw(true);
    }
    if (getenv("SMW_CG_FROM")) {
        int f0 = atoi(getenv("SMW_CG_FROM")), f1 = atoi(getenv("SMW_CG_TO"));
        if (g_ds_frames == f0 || g_ds_frames == f1) CALLGRIND_TOGGLE_COLLECT;
    }
    {
        unsigned long long t = __rdtsc();
        if (s_tsc_last && getenv("SMW_FRAMECOST") && g_ds_frames >= atoi(getenv("SMW_FRAMECOST")))
            s_frame_cost.push_back(std::make_pair(t - s_tsc_last, g_ds_frames));
        static FILE *flog = getenv("SMW_FRAMELOG") ? fopen(getenv("SMW_FRAMELOG"), "w") : NULL;
        if (flog && s_tsc_last) fprintf(flog, "%d %llu %u %u %u %u\n", g_ds_frames, t - s_tsc_last,
                                        g_stat_px_screen, g_stat_px_other, g_stat_px_clear, g_stat_blits);
        g_stat_px_screen = g_stat_px_other = g_stat_px_clear = g_stat_blits = 0;
        s_tsc_last = t;
    }
    {
        void *shown; SDL_Surface *bg; int bgx, bgy;
        if (!was_skipped && DS_ScreenEndFrame(&shown, &bg, &bgx, &bgy)) {
            s_shown = (Uint16 *)shown; s_shown_bg = bg; s_shown_bgx = bgx; s_shown_bgy = bgy;
        }
    }
    // SMW_HASHLOG: hash of every shown frame (pixel identity checks)
    {
        static FILE *hlog = getenv("SMW_HASHLOG") ? fopen(getenv("SMW_HASHLOG"), "w") : NULL;
        if (hlog) {
            Uint32 h = 2166136261u;
            for (int y = 0; y < 192; y++) {
                Uint16 *row = s_shown ? s_shown + y * 256 : (Uint16 *)((Uint8 *)screen->pixels + y * screen->pitch);
                for (int x = 0; x < 256; x++) {
                    Uint16 p = row[x];
                    if (!(p & 0x8000)) {
                        int bx = x - s_shown_bgx, by = y - s_shown_bgy;
                        p = 0;
                        if (s_shown_bg && bx >= 0 && bx < 256 && by >= 0 && by < 192)
                            p = ((Uint16 *)((Uint8 *)s_shown_bg->pixels + by * s_shown_bg->pitch))[bx];
                    }
                    p &= 0x7fff;
                    h = (h ^ p) * 16777619u;
                }
            }
            fprintf(hlog, "%d %08x\n", g_ds_frames, h);
            if (getenv("SMW_HASHSHOT") && atoi(getenv("SMW_HASHSHOT")) == g_ds_frames) {
                char fn[512]; snprintf(fn, sizeof fn, "%s.f%d.ppm", getenv("SMW_HASHLOG"), g_ds_frames);
                save_shot(screen, fn);
            }
        }
    }
    g_ds_frames++;
    size_t u = heap_used();
    if (u > s_peak) {
        s_peak = u;
        if (getenv("SMW_PEAKLOG")) printf("[frame %d] new heap peak %zuK (pixels live %zuK, fallbacks live %zuK)\n", g_ds_frames, u / 1024, DS_PixelLive() / 1024, DS_PixelFallbackLive() / 1024);
    }
    {   // heap used by everything but the image pixels
        size_t np = u - DS_PixelHeapSize() - DS_PixelFallbackLive();
        if (np > s_nonpixel_peak) {
            s_nonpixel_peak = np;
            if (getenv("SMW_PEAKLOG")) printf("[frame %d] new non-pixel peak %zuK\n", g_ds_frames, np / 1024);
        }
    }
    DS_AudioUpdate();
    script_tick(screen);
}

static void script_tick(SDL_Surface *screen)
{
    if (s_wait > 0) {
        if (--s_wait == 0 && s_held) set_held(0);
        return;
    }
    while (s_pc < s_script.size()) {
        Cmd &c = s_script[s_pc++];
        if (c.op == "run") { s_wait = atoi(c.arg.c_str()); return; }
        if (c.op == "press") { set_held(parse_keys(c.arg)); s_wait = c.n > 0 ? c.n : 1; return; }
        if (c.op == "key") { int k = atoi(c.arg.c_str()); push_key(SDL_KEYDOWN, k); push_key(SDL_KEYUP, k); s_wait = c.n > 0 ? c.n : 1; return; }
        if (c.op == "hold") { set_held(parse_keys(c.arg)); continue; }
        if (c.op == "release") { set_held(0); continue; }
        if (c.op == "shot") { save_shot(screen, c.arg.c_str()); continue; }
        if (c.op == "pix") { extern void DS_DumpPixelsWrap(); DS_DumpPixelsWrap(); continue; }
        if (c.op == "mem") { printf("[frame %d] heap %zuK peak %zuK budget %zuK\n", g_ds_frames, heap_used() / 1024, s_peak / 1024, s_budget / 1024); continue; }
        if (c.op == "quit") { report_frames(); if (getenv("SMW_PEAKTEXT")) printf("%s", DS_PeakText()); printf("non-pixel heap peak %zuK\n", s_nonpixel_peak / 1024); }
        if (c.op == "quit") { printf("[frame %d] quit, peak heap %zuK of %zuK, pixel peak %zuK, region %zuK, compactions %d, fallbacks %d\n", g_ds_frames, s_peak / 1024, s_budget / 1024, DS_PixelPeak() / 1024, DS_PixelHeapSize() / 1024, DS_PixelCompactions(), DS_PixelFallbacks()); exit(0); }
    }
    if (s_pc >= s_script.size()) {
        printf("[frame %d] script end, peak heap %zuK of %zuK\n", g_ds_frames, s_peak / 1024, s_budget / 1024);
        exit(0);
    }
}

// ---------------------------------------------------------------------------
static const char *s_home = "/tmp/smwds_home/";
const char *DS_HomeDir() { return s_home; }

extern int smw_main(int argc, char *argv[]);

int main(int argc, char *argv[])
{
    if (argc < 3) {
        fprintf(stderr, "usage: smwhost <nitrofiles dir> <script> [binary size bytes]\n");
        return 1;
    }
#ifndef __SANITIZE_ADDRESS__
    mallopt(M_MMAP_MAX, 0);           // like newlib: no mmap for big blocks
    mallopt(M_TRIM_THRESHOLD, 128 * 1024);
#endif
    size_t binsize = argc > 3 ? (size_t)atol(argv[3]) : 1400 * 1024;
    s_budget = 4 * 1024 * 1024 - binsize - 64 * 1024;
    FILE *f = fopen(argv[2], "r");
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        char op[32] = "", arg[400] = "";
        int n = 0;
        if (sscanf(line, "%31s %399s %d", op, arg, &n) >= 1 && op[0] != '#')
            s_script.push_back({op, arg, n});
    }
    if (f) fclose(f);
    DS_InitPixelHeap(getenv("SMW_KEEP_KB") ? atoi(getenv("SMW_KEEP_KB")) * 1024 : 1250 * 1024);
    // SMW_HOME: a separate save folder per run (parallel test runs)
    if (getenv("SMW_HOME")) {
        static std::string home = std::string(getenv("SMW_HOME")) + "/";
        s_home = home.c_str();
    }
    mkdir(s_home, 0775);
    std::string root = argv[1];
    if (root.back() != '/') root += '/';
    chdir(root.c_str());
    static char a0[] = "smw";
    char *args[] = {a0, (char *)root.c_str(), NULL};
    return smw_main(2, args);
}
