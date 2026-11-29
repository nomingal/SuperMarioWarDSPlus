// System glue for the DS port: init, timing, input events, file and image loading.
#include <nds.h>
#include <filesystem.h>
#include <fat.h>
#include <malloc.h>
#include <stdarg.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <sys/iosupport.h>
#include "SDL.h"
#include "SDL_image.h"
#include "SDL_mixer.h"
#include "ds_port.h"
#include <new>
#include <exception>

int g_ds_frames = 0;

// ---------------------------------------------------------------------------
// timing: 1 ms tick counter driven by timer 2
// ---------------------------------------------------------------------------
// Timers 2/3 belong to calico's tick scheduler: never program them directly.
// Time comes from tickGetCount(), the watchdog is a calico TickTask.
static volatile Uint32 s_last_present = 0;
static volatile int s_watchdog_shown = 0;
static volatile int s_free_kb = 0; // updated by DS_Present / DS_SetStage (not from IRQs)
static char s_stage[72] = "start";

// What the game is doing right now (shown by the watchdog if it gets stuck)
extern "C" void DS_SetStage(const char *what)
{
    size_t n = strlen(what);
    const char *p = n > 60 ? what + n - 60 : what;
    strncpy(s_stage, p, sizeof(s_stage) - 1);
    s_stage[sizeof(s_stage) - 1] = 0;
    s_free_kb = (int)(DS_FreeMem() / 1024);
}

extern "C" Uint32 SDL_GetTicks(void)
{
    return (Uint32)(tickGetCount() * 1000 / TICK_FREQ);
}

extern "C" void SDL_Delay(Uint32 ms)
{
    if (ms == 0) {
        threadYield();
        return;
    }
    threadSleep(ms * 1000);
}


// ---------------------------------------------------------------------------
// memory info
// ---------------------------------------------------------------------------
extern "C" char *fake_heap_end;
extern "C" char *fake_heap_start;

extern "C" size_t DS_FreeMem(void)
{
    struct mallinfo mi = mallinfo();
    char *top = (char *)sbrk(0);
    // end of the heap in DS mode (top 48 KB of the 4 MB are reserved)
    char *end = fake_heap_end ? fake_heap_end : (char *)0x023F4000;
    size_t untouched = end > top ? (size_t)(end - top) : 0;
    return untouched + mi.fordblks;
}

static void sub_screen_show(bool on);

extern "C" void DS_ReportOOM(int bytes)
{
    sub_screen_show(true);
    iprintf("\x1b[31mOOM %d bytes (free %d)\x1b[39m\n", bytes, (int)DS_FreeMem());
}

extern "C" void DS_Status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    viprintf(fmt, ap);
    va_end(ap);
}

// ---------------------------------------------------------------------------
// init
// ---------------------------------------------------------------------------
static bool s_inited = false;

// The bottom screen holds the log console. It stays dark (master brightness
// faded to black: the backlight itself is controlled by the ARM7) until it is
// touched; touching it again darkens it. Errors light it up.
static bool s_sub_shown = false;
static void sub_screen_show(bool on)
{
    s_sub_shown = on;
    REG_MASTER_BRIGHT_SUB = on ? 0 : (2 << 14) | 16; // mode 2 (darken), factor 16: black
}

// leaving the game: the loader gets the bottom screen back as it was
static void ds_exit(void)
{
    REG_MASTER_BRIGHT_SUB = 0;
    _exit(0); // no global destructors (nothing is left to save)
}

extern "C" int SDL_Init(Uint32)
{
    if (s_inited) return 0;
    s_inited = true;
    // bottom screen: text console for status output
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    // bank H is 32K: font tiles at 0, map at 16K
    consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 8, 0, false, true);
    sub_screen_show(false);
    // (no watchdog: printing from IRQ context is not safe while the game prints)
    return 0;
}

// Free VRAM used as storage for the four 256x192 RGB555 map layers.
// Bank A is the top screen frame buffer, bank H holds the bottom console.
extern "C" void *DS_VRAMSlot(int slot)
{
    // Map layers. The animation copies ([1]) share the memory of [0]: the
    // background is shown by the hardware from bank B, the front layer is
    // read by the CPU from bank D.
    switch (slot) {
    case 0: case 1: return (void *)0x06020000; // bank B, main BG (BG2)
    case 2: case 3: return (void *)0x06860000; // bank D, LCD
    default: return NULL;
    }
}

// World map surfaces (only while the world map menu is open, the screen is
// then single buffered in bank A): banks B+C (256K) and D+E (192K)
// second screen buffer while the world map is open: the end of bank C, after
// the first world map surface (bank B + the first 150 KB of B..C)
extern "C" void *DS_WorldBackBuffer(void) { return (void *)0x06048000; }

extern "C" void *DS_WorldVRAM(int i, size_t *bytes)
{
    if (i == 0) { *bytes = 256 * 1024; return (void *)0x06020000; }
    if (i == 1) { *bytes = 192 * 1024; return (void *)0x06860000; }
    *bytes = 0;
    return NULL;
}

// Tile animation page during a game: banks E+F+G (96K, LCD)
extern "C" void *DS_AnimPageVRAM(size_t *bytes)
{
    *bytes = 96 * 1024;
    return (void *)0x06880000;
}

extern "C" void DS_ShowBuffer(void *fb)
{
    REG_BG3CNT = BG_BMP16_256x256 | BG_BMP_BASE(((u32)fb - 0x06000000) >> 14) | BG_PRIORITY(0);
    videoSetMode(MODE_5_2D | DISPLAY_BG3_ACTIVE);
}

extern "C" void DS_VideoInit(void)
{
    SDL_Init(0);
    // A, C: overlay buffers (BG3, 16 bit bitmap, double buffered)
    // B: game background (BG2), D+E: front layer / world map, F, G: unused
    vramSetBankA(VRAM_A_MAIN_BG_0x06000000);
    vramSetBankB(VRAM_B_MAIN_BG_0x06020000);
    vramSetBankC(VRAM_C_MAIN_BG_0x06040000);
    vramSetBankD(VRAM_D_LCD);
    vramSetBankE(VRAM_E_LCD);
    vramSetBankF(VRAM_F_LCD);
    vramSetBankG(VRAM_G_LCD);
    for (int i = 0; i < 3 * 128 * 1024 / 4; i++) ((volatile u32 *)0x06000000)[i] = 0;
    videoSetMode(MODE_5_2D | DISPLAY_BG3_ACTIVE);
    REG_BG3CNT = BG_BMP16_256x256 | BG_BMP_BASE(0) | BG_PRIORITY(0);
    REG_BG3PA = 1 << 8; REG_BG3PB = 0; REG_BG3PC = 0; REG_BG3PD = 1 << 8;
    REG_BG3X = 0; REG_BG3Y = 0;
    REG_BG2CNT = BG_BMP16_256x256 | BG_BMP_BASE(8) | BG_PRIORITY(1);
    REG_BG2PA = 1 << 8; REG_BG2PB = 0; REG_BG2PC = 0; REG_BG2PD = 1 << 8;
    REG_BG2X = 0; REG_BG2Y = 0;
    BG_PALETTE[0] = 0; // backdrop: black
    DS_ScreenSetBuffers((void *)0x06000000, (void *)0x06040000);
    lcdMainOnTop();
}

extern "C" int SDL_InitSubSystem(Uint32) { return 0; }
extern "C" void SDL_QuitSubSystem(Uint32) {}
extern "C" void SDL_Quit(void) {}

static SDL_version s_ver = {1, 2, 15};
extern "C" const SDL_version *SDL_Linked_Version(void) { return &s_ver; }
extern "C" const SDL_version *IMG_Linked_Version(void) { return &s_ver; }
extern "C" int IMG_Init(int f) { return f; }
extern "C" void IMG_Quit(void) {}

// ---------------------------------------------------------------------------
// input -> SDL key events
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
    e.key.state = type == SDL_KEYDOWN ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.sym = (SDLKey)sym;
    s_qtail = next;
    if (sym >= 0 && sym < SDLK_LAST) s_keystate[sym] = type == SDL_KEYDOWN;
}

static const struct { u32 mask; int sym; } s_map[] = {
    {KEY_A, DSKEY_A}, {KEY_B, DSKEY_B}, {KEY_X, DSKEY_X}, {KEY_Y, DSKEY_Y},
    {KEY_L, DSKEY_L}, {KEY_R, DSKEY_R}, {KEY_START, DSKEY_START}, {KEY_SELECT, DSKEY_SELECT},
    {KEY_UP, DSKEY_UP}, {KEY_DOWN, DSKEY_DOWN}, {KEY_LEFT, DSKEY_LEFT}, {KEY_RIGHT, DSKEY_RIGHT},
};

static u32 s_prevkeys = 0;

static void poll_buttons(void)
{
    scanKeys();
    u32 held = keysHeld();
    u32 down = held & ~s_prevkeys;
    u32 up = s_prevkeys & ~held;
    s_prevkeys = held;
    if (down & KEY_TOUCH) sub_screen_show(!s_sub_shown); // logs on / off
    for (unsigned i = 0; i < sizeof(s_map) / sizeof(s_map[0]); i++) {
        if (down & s_map[i].mask) push_key(SDL_KEYDOWN, s_map[i].sym);
        if (up & s_map[i].mask) push_key(SDL_KEYUP, s_map[i].sym);
    }
}

extern "C" int SDL_PollEvent(SDL_Event *event)
{
    if (s_qhead == s_qtail) return 0;
    if (event) *event = s_queue[s_qhead];
    s_qhead = (s_qhead + 1) % EVQ;
    return 1;
}

extern "C" int SDL_WaitEvent(SDL_Event *event)
{
    while (s_qhead == s_qtail) {
        // (the controls menu waits here for the key to assign)
        if (!pmMainLoop())
            ds_exit();
        swiWaitForVBlank();
        poll_buttons();
    }
    return SDL_PollEvent(event);
}

extern "C" Uint8 *SDL_GetKeyState(int *numkeys)
{
    if (numkeys) *numkeys = SDLK_LAST;
    return s_keystate;
}

extern "C" SDLMod SDL_GetModState(void) { return KMOD_NONE; }

extern "C" int SDL_NumJoysticks(void) { return 0; }
extern "C" SDL_Joystick *SDL_JoystickOpen(int) { return NULL; }
extern "C" void SDL_JoystickClose(SDL_Joystick *) {}
extern "C" int SDL_JoystickEventState(int) { return 0; }
extern "C" const char *SDL_JoystickName(int) { return "DS"; }

// ---------------------------------------------------------------------------
// present
// ---------------------------------------------------------------------------
static Uint32 s_lastframe_ticks = 0;
static int s_fps_frames = 0;
static Uint32 s_fps_t0 = 0;
static Uint32 s_busy = 0;

// ---------------------------------------------------------------------------
// Frame skipping (games only): the game logic must run 60 times per second.
// When a frame finishes more than one video frame late, the next one runs its
// logic without drawing (and without waiting for the vblank) to catch up.
// ---------------------------------------------------------------------------
static bool s_skip_allowed = false;
static bool s_skipping = false;
static int s_consecutive_skips = 0;
static u64 s_sched_base = 0;
static u32 s_sched_frames = 0;
static int s_drawn_frames = 0;
// one DS video frame: 560190 cycles of the 33.513982 MHz bus clock
static const u64 s_frame_ticks_x1000 = (u64)TICK_FREQ * 560190ULL * 1000ULL / 33513982ULL;

extern "C" void DS_SetFrameSkip(bool allowed)
{
    s_skip_allowed = allowed;
    s_sched_frames = 0;
    s_sched_base = tickGetCount();
    s_consecutive_skips = 0;
    if (s_skipping) {
        s_skipping = false;
        DS_SetNoDraw(false);
    }
}

// Main menu "Exit": calico returns to the loader that started the game when
// it left a return point (homebrew menu stub), and powers the DS off when not.
extern "C" void DS_ExitToLoader(void)
{
    Mix_HaltMusic();
    Mix_HaltChannel(-1);
    ds_exit(); // no global destructors (the options are already saved)
}

extern "C" void DS_Present(SDL_Surface *screen)
{
    // power management: sleeps while the hinge is closed (returns after the
    // wakeup, the frame skipper then resyncs as after a long load) and asks
    // the app to quit on a power button press (DSi) or a reset request
    if (!pmMainLoop())
        ds_exit(); // no global destructors: nothing is left to save
    Uint32 before = SDL_GetTicks();
    s_busy += before - s_lastframe_ticks;
    void *shown = NULL;
    SDL_Surface *bg = NULL;
    int bgx = 0, bgy = 0;
    bool changed = false;
    if (s_skipping) {
        // this frame only ran the game logic
        s_skipping = false;
        DS_SetNoDraw(false);
    } else {
        changed = DS_ScreenEndFrame(&shown, &bg, &bgx, &bgy);
        DS_AudioIdleFeed(); // music file reads in the time left
        // switch buffers during vblank (takes effect with the next frame)
        swiWaitForVBlank();
        s_drawn_frames++;
    }
    if (s_skip_allowed) {
        u64 now = tickGetCount();
        s_sched_frames++;
        u64 due = s_sched_base + (u64)s_sched_frames * s_frame_ticks_x1000 / 1000;
        u64 frame = s_frame_ticks_x1000 / 1000;
        if (now > due + 8 * frame) {
            // far behind (loading...): don't try to catch up
            s_sched_base = now;
            s_sched_frames = 0;
            s_consecutive_skips = 0;
        } else if (now > due + frame && s_consecutive_skips < 3) {
            s_skipping = true;
            s_consecutive_skips++;
            DS_SetNoDraw(true);
        } else {
            s_consecutive_skips = 0;
        }
    }
    if (changed) {
        REG_BG3CNT = BG_BMP16_256x256 | BG_BMP_BASE(((u32)shown - 0x06000000) >> 14) | BG_PRIORITY(0);
        if (bg) {
            REG_BG2CNT = BG_BMP16_256x256 | BG_BMP_BASE(((u32)bg->pixels - 0x06000000) >> 14) | BG_PRIORITY(1);
            REG_BG2X = -(bgx << 8);
            REG_BG2Y = -(bgy << 8);
            videoSetMode(MODE_5_2D | DISPLAY_BG3_ACTIVE | DISPLAY_BG2_ACTIVE);
        } else {
            videoSetMode(MODE_5_2D | DISPLAY_BG3_ACTIVE);
        }
    }
    s_lastframe_ticks = SDL_GetTicks();
    s_last_present = s_lastframe_ticks;
    if ((g_ds_frames & 15) == 0) s_free_kb = (int)(DS_FreeMem() / 1024);
    s_watchdog_shown = 0;

    g_ds_frames++;
    if (++s_fps_frames >= 60) {
        Uint32 now = SDL_GetTicks();
        Uint32 dt = now - s_fps_t0;
        if (dt == 0) dt = 1;
        // fps = frames actually drawn (the game logic always runs at 60)
        iprintf("\x1b[0;0Hfps %2d.%d cpu %3d%% free %4dK top %06lx  ",
                (int)(s_drawn_frames * 1000 / dt), (int)((s_drawn_frames * 10000 / dt) % 10),
                (int)(s_busy * 100 / dt), (int)(DS_FreeMem() / 1024),
                ((unsigned long)sbrk(0)) & 0xffffff);
        s_fps_frames = 0;
        s_drawn_frames = 0;
        s_fps_t0 = now;
        s_busy = 0;
    }

    DS_AudioUpdate();
    poll_buttons();
}

// ---------------------------------------------------------------------------
// settings directory: SD card / flashcart when available
// ---------------------------------------------------------------------------
static const char *s_home = "nitro:/";
const char *DS_HomeDir() { return s_home; }

// ---------------------------------------------------------------------------
// NitroFS: the game data is inside the .nds. Calico finds it through argv[0]
// (needs the SD card file system mounted first) or the Slot-1 card. Some
// flashcart loaders pass no argv: then look for our own .nds on the SD card,
// recognised by its banner title, and mount it ourselves.
// ---------------------------------------------------------------------------
static bool s_fat_ok = false;

// SD card cache (flashcarts): the default 16 pages x 8 sectors costs 64 KB of
// the 4 MB once the card is mounted (it isn't on emulators without DLDI).
// The game only reads files sequentially, 4 pages (16 KB) are plenty.
extern "C" { unsigned g_dvmDefaultCachePages = 4; }
static NitroRom s_own_rom;

static bool rom_read(void *user, u32 offset, void *buf, u32 size)
{
    FILE *f = (FILE *)user;
    if (fseek(f, offset, SEEK_SET) != 0) return false;
    return fread(buf, 1, size, f) == size;
}

static void rom_close(void *user) { fclose((FILE *)user); }
static const NitroRomIface s_rom_iface = {rom_read, rom_close};

// Which .nds is this? 2: the very file that is running (same layout as the
// header the loader left in memory), 1: another copy or version of the game
// (banner title "Super Mario War DS+", UTF-16 at banner + 0x240), 0: other.
static int rom_kind(FILE *f, NitroRomParams *p)
{
    static const char title[] = "Super Mario War DS+";
    const int n = sizeof(title) - 1;
    u8 hdr[0x70];
    if (fseek(f, 0, SEEK_SET) != 0 || fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) return 0;
    u32 banner;
    memcpy(&banner, hdr + 0x68, 4);
    if (banner == 0) return 0;
    u8 t[2 * sizeof(title)];
    if (fseek(f, banner + 0x240, SEEK_SET) != 0 || fread(t, 1, 2 * n, f) != (size_t)(2 * n)) return 0;
    for (int i = 0; i < n; i++)
        if (t[2 * i] != (u8)title[i] || t[2 * i + 1] != 0) return 0;
    memcpy(&p->fnt_offset, hdr + 0x40, 4); memcpy(&p->fnt_sz, hdr + 0x44, 4);
    memcpy(&p->fat_offset, hdr + 0x48, 4); memcpy(&p->fat_sz, hdr + 0x4C, 4);
    // ARM9/ARM7 offsets and sizes, file name and allocation tables
    const u8 *self = (const u8 *)g_envAppNdsHeader;
    return memcmp(hdr + 0x20, self + 0x20, 0x30) == 0 ? 2 : 1;
}

static char s_other_rom[256]; // first other copy of the game seen (fallback)

static bool mount_rom_file(const char *path, int min_kind)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    NitroRomParams p;
    memset(&p, 0, sizeof(p));
    int kind = rom_kind(f, &p);
    if (kind < min_kind) {
        if (kind == 1 && !s_other_rom[0] && strlen(path) < sizeof(s_other_rom))
            strcpy(s_other_rom, path);
        fclose(f);
        return false;
    }
    if (!nitroromOpen(&s_own_rom, &p, &s_rom_iface, f)) { fclose(f); return false; }
    if (!nitroFSMount(&s_own_rom)) { nitroromClose(&s_own_rom); return false; }
    iprintf("data: %s\n", path);
    return true;
}

static bool has_nds_ext(const char *n)
{
    size_t l = strlen(n);
    return l > 4 && n[l - 4] == '.' && (n[l - 3] | 32) == 'n' && (n[l - 2] | 32) == 'd' && (n[l - 1] | 32) == 's';
}

// Is the device of a path ("fat:/", "sd:/") mounted? newlib's mkdir/opendir
// on a device that doesn't exist dereference a null pointer.
static bool device_mounted(const char *path)
{
    int d = FindDevice(path);
    if (d < 0) return false;
    const devoptab_t *t = devoptab_list[d];
    return t && t->open_r && t->mkdir_r && t->diropen_r;
}

// depth limited search for the running .nds
static bool find_own_rom(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *e;
    bool found = false;
    int scanned = 0;
    while (!found && (e = readdir(d)) != NULL && scanned++ < 400) {
        if (e->d_name[0] == '.') continue;
        char path[512];
        snprintf(path, sizeof(path), "%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", e->d_name);
        bool is_dir = e->d_type == DT_DIR;
        if (e->d_type == DT_UNKNOWN) {
            struct stat st;
            is_dir = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
        }
        if (is_dir) {
            if (depth > 0) found = find_own_rom(path, depth - 1);
        } else if (has_nds_ext(e->d_name)) {
            found = mount_rom_file(path, 2);
        }
    }
    closedir(d);
    return found;
}

static bool init_nitrofs(void)
{
    if (nitroFSInit(NULL)) return true;
    iprintf("searching the SD card for the game data...\n");
    // fat: flashcart (or the DS mode SD), sd: the DSi's own SD card slot
    if ((device_mounted("fat:/") && find_own_rom("fat:/", 3)) ||
        (device_mounted("sd:/") && find_own_rom("sd:/", 3)))
        return true;
    // the loader left no usable header: take the first copy of the game
    return s_other_rom[0] && mount_rom_file(s_other_rom, 1);
}

// settings go to /data/smwds/ on the first writable card: the flashcart's
// (fat:, also the SD card of a DSi running in DS mode) or the DSi's own SD
// card slot (sd:, DSi mode: TWiLight Menu++, Unlaunch...)
static bool try_save_dir(const char *root, const char *home)
{
    if (!device_mounted(root)) return false;
    char p[64];
    snprintf(p, sizeof p, "%sdata", root);
    mkdir(p, 0775);
    snprintf(p, sizeof p, "%sdata/smwds", root);
    mkdir(p, 0775);
    snprintf(p, sizeof p, "%s.probe", home);
    FILE *f = fopen(p, "wb");
    if (!f) return false;
    fclose(f);
    s_home = home;
    return true;
}

static void init_save_dir(void)
{
    // (each one that is mounted: fatInitDefault's result doesn't say which)
    if (!try_save_dir("fat:/", "fat:/data/smwds/"))
        try_save_dir("sd:/", "sd:/data/smwds/");
    iprintf("saves: %s\n", s_home);
}

// ---------------------------------------------------------------------------
// entry point: mount the file system and run the game's main()
// ---------------------------------------------------------------------------
extern int smw_main(int argc, char *argv[]);

static void ds_out_of_memory(void)
{
    sub_screen_show(true);
    iprintf("\x1b[31m\nOUT OF MEMORY (new)\nfree %d bytes\x1b[39m\n", (int)DS_FreeMem());
    while (1) swiWaitForVBlank();
}

static void ds_terminate(void)
{
    sub_screen_show(true);
    iprintf("\x1b[31m\nFATAL: uncaught C++ exception\nfree %d bytes\x1b[39m\n", (int)DS_FreeMem());
    while (1) swiWaitForVBlank();
}

// crash dump (libnds, on the bottom screen): light the screen up first
static ExcptHandler s_default_excpt = NULL;
static void ds_exception(ExcptContext *ctx, unsigned flags)
{
    REG_MASTER_BRIGHT_SUB = 0;
    if (s_default_excpt) s_default_excpt(ctx, flags);
}

int main(int argc, char *argv[])
{
    defaultExceptionHandler();
    {
        extern ExcptHandler g_excptHandler;
        s_default_excpt = g_excptHandler;
        setExceptionHandler(ds_exception);
    }
    std::set_new_handler(ds_out_of_memory);
    std::set_terminate(ds_terminate);
    SDL_Init(0);
    iprintf("Super Mario War DS+\n");
    // the SD card first: NitroFS may need it to open the .nds (argv[0])
    s_fat_ok = fatInitDefault();
    if (!init_nitrofs()) {
        sub_screen_show(true);
        iprintf("\x1b[31mGame data (NitroFS) not found!\x1b[39m\n");
        iprintf("Keep the .nds on the SD card\nand start it from the\nflashcart menu.\n");
        while (pmMainLoop()) swiWaitForVBlank();
        return 0;
    }
    init_save_dir();
    iprintf("heap %08lx-%08lx top %08lx\nfree %dK\n", (unsigned long)fake_heap_start,
            (unsigned long)fake_heap_end, (unsigned long)sbrk(0), (int)(DS_FreeMem() / 1024));
    // all image pixels live in a compacting region (see ds_video.cpp);
    // 1.25 MB stay in the normal heap for everything else
    DS_InitPixelHeap(1250 * 1024);
    iprintf("pixel heap %dK, free %dK\n", (int)(DS_PixelHeapSize() / 1024), (int)(DS_FreeMem() / 1024));
    chdir("nitro:/");
    static char arg0[] = "smw";
    static char arg1[] = "nitro:/";
    char *args[] = {arg0, arg1, NULL};
    int r = smw_main(2, args);
    REG_MASTER_BRIGHT_SUB = 0;
    return r;
}
