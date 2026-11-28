// SDL video emulation for the Nintendo DS port of Super Mario War.
//
// The game renders in a 640x480 "logical" space. On the DS every surface keeps
// that logical size in w/h but stores its pixels scaled down (normally 2/5,
// i.e. 640x480 -> 256x192). Tile based surfaces use a cell aligned scale
// (32 -> 13 pixels) so tiles never bleed into their neighbours.
//
// Blits are done in logical coordinates and mapped per destination pixel:
// each destination pixel samples the source pixel under its centre.

#include <nds.h>
#include <malloc.h>
#include <stdarg.h>
#include "SDL.h"
#include "ds_port.h"

static char g_error[256] = "";

extern "C" const char *SDL_GetError(void) { return g_error; }
extern "C" void SDL_SetError(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_error, sizeof(g_error), fmt, ap);
    va_end(ap);
}

// ---------------------------------------------------------------------------
// formats
// Aloss is (ab)used to carry the storage kind so SDL_MapRGB knows the layout.
// ---------------------------------------------------------------------------
static void init_format(SDL_PixelFormat *f, int kind)
{
    memset(f, 0, sizeof(*f));
    f->Aloss = (Uint8)kind;
    f->alpha = 255;
    if (kind == DSK_RGB24) {
        f->BitsPerPixel = 24; f->BytesPerPixel = 3;
        f->Rshift = 0; f->Gshift = 8; f->Bshift = 16;
        f->Rmask = 0xff; f->Gmask = 0xff00; f->Bmask = 0xff0000;
    } else {
        // DS native RGB555 (also used to express keys of 8 bit surfaces)
        f->BitsPerPixel = (kind == DSK_S8) ? 8 : 16;
        f->BytesPerPixel = (kind == DSK_S8) ? 1 : 2;
        f->Rloss = 3; f->Gloss = 3; f->Bloss = 3;
        f->Rshift = 0; f->Gshift = 5; f->Bshift = 10;
        f->Rmask = 0x1f; f->Gmask = 0x3e0; f->Bmask = 0x7c00;
    }
}

static inline Uint16 rgb555(Uint8 r, Uint8 g, Uint8 b)
{
    // bit 15 set: opaque pixel for the DS bitmap backgrounds
    return (Uint16)(0x8000 | (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
}

extern "C" Uint32 SDL_MapRGB(const SDL_PixelFormat *fmt, Uint8 r, Uint8 g, Uint8 b)
{
    if (fmt && fmt->Aloss == DSK_RGB24)
        return (Uint32)r | ((Uint32)g << 8) | ((Uint32)b << 16);
    return rgb555(r, g, b);
}

extern "C" Uint32 SDL_MapRGBA(const SDL_PixelFormat *fmt, Uint8 r, Uint8 g, Uint8 b, Uint8)
{
    return SDL_MapRGB(fmt, r, g, b);
}

extern "C" void SDL_GetRGB(Uint32 p, const SDL_PixelFormat *fmt, Uint8 *r, Uint8 *g, Uint8 *b)
{
    if (fmt && fmt->Aloss == DSK_RGB24) {
        *r = p & 0xff; *g = (p >> 8) & 0xff; *b = (p >> 16) & 0xff;
    } else {
        *r = (p & 0x1f) << 3; *g = ((p >> 5) & 0x1f) << 3; *b = ((p >> 10) & 0x1f) << 3;
    }
}

// ---------------------------------------------------------------------------
// surface management
// ---------------------------------------------------------------------------
static inline int ceil_div(int a, int b) { return (a + b - 1) / b; }

// Retained blits (see "Retained blits" below): hooks on writes to surfaces
static bool s_defer_on = false;       // game frame blits being deferred
static int s_nwatch = 0;              // surfaces used by retained blits
static void watch_write_slow(const SDL_Surface *s, bool freeing);
static void kept_reset(int b);
static inline void watch_write(const SDL_Surface *s)
{
    if (s_nwatch || s_defer_on) watch_write_slow(s, false);
}

// ---------------------------------------------------------------------------
// Compacting pixel heap.
// newlib's malloc can't move blocks, and the big image buffers that are loaded
// and dropped all the time (tilesets, backgrounds, menu pictures...) leave
// holes that end up wasting hundreds of KB on a 4 MB machine. All pixel
// buffers live in one region instead; when a request doesn't fit any gap the
// live buffers are slid down (compacted) and every surface pointing into a
// moved buffer is fixed up (surfaces are kept in a registry). Pixel pointers
// are never kept across allocations, so moving them is safe.
// ---------------------------------------------------------------------------
struct PHBlock {
    PHBlock *next;      // address ordered
    Uint32 size;        // bytes including this header
    DSPixBuf *owner;
    Uint32 pad[5];      // header = 32 bytes: data stays 32 byte aligned
};

static Uint8 *s_ph_base = NULL;
static Uint32 s_ph_size = 0;
static PHBlock *s_ph_head = NULL;
static Uint32 s_ph_used = 0;
static SDL_Surface *s_registry = NULL;
static size_t s_pix_live = 0, s_pix_peak = 0;
static int s_compactions = 0;
static int s_fallbacks = 0;
static size_t s_fallback_live = 0;
extern "C" size_t DS_PixelFallbackLive(void) { return s_fallback_live; }

extern "C" size_t DS_PixelPeak(void) { return s_pix_peak; }
extern "C" size_t DS_PixelLive(void) { return s_pix_live; }
extern "C" int DS_PixelCompactions(void) { return s_compactions; }
extern "C" size_t DS_PixelHeapSize(void) { return s_ph_size; }
extern "C" int DS_PixelFallbacks(void) { return s_fallbacks; }

#ifdef DS_HOST
// debug: what was alive at the pixel peak
static char s_peak_text[4096];
void DS_SnapshotPeak(void)
{
    struct E { size_t sz; int w, h, kind; } e[64];
    int n = 0;
    for (SDL_Surface *s = s_registry; s; s = s->reg_next) {
        if (!s->buf) continue;
        size_t sz = (size_t)s->buf->pool;
        if (sz < 20000) continue;
        bool dup = false;
        for (int i = 0; i < n; i++) if (e[i].sz == sz && e[i].w == s->w && e[i].h == s->h) { dup = true; break; }
        if (dup || n >= 64) continue;
        e[n].sz = sz; e[n].w = s->w; e[n].h = s->h; e[n].kind = s->kind; n++;
    }
    int len = snprintf(s_peak_text, sizeof(s_peak_text), "peak %zuK, buffers >= 20K:\n", s_pix_live / 1024);
    for (int i = 0; i < n && len < (int)sizeof(s_peak_text) - 64; i++)
        len += snprintf(s_peak_text + len, sizeof(s_peak_text) - len, "  %7zu %4dx%-4d kind %d\n", e[i].sz, e[i].w, e[i].h, e[i].kind);
}
extern "C" const char *DS_PeakText(void) { return s_peak_text; }

// debug: largest live pixel buffers
extern "C" void DS_DumpPixels(void)
{
    struct E { size_t sz; int w, h, kind; } e[2048];
    int n = 0;
    for (SDL_Surface *s = s_registry; s && n < 2048; s = s->reg_next) {
        if (!s->buf) continue;
        bool dup = false;
        for (SDL_Surface *t = s_registry; t != s; t = t->reg_next) if (t->buf == s->buf) { dup = true; break; }
        if (dup) continue;
        e[n].sz = (size_t)s->buf->pool; e[n].w = s->w; e[n].h = s->h; e[n].kind = s->kind; n++;
    }
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (e[j].sz > e[i].sz) { E t = e[i]; e[i] = e[j]; e[j] = t; }
    size_t tot = 0;
    for (int i = 0; i < n; i++) tot += e[i].sz;
    printf("live pixel buffers: %d, %zuK\n", n, tot / 1024);
    for (int i = 0; i < n && i < 30; i++) printf("  %7zu  %4dx%-4d kind %d\n", e[i].sz, e[i].w, e[i].h, e[i].kind);
}
#endif
extern "C" void DS_UseTilesetSlot(int) {}
extern "C" void DS_InitTilesetSlots(void) {}

static void reg_add(SDL_Surface *s)
{
    s->reg_prev = NULL;
    s->reg_next = s_registry;
    if (s_registry) s_registry->reg_prev = s;
    s_registry = s;
}

static void reg_remove(SDL_Surface *s)
{
    if (s->reg_prev) s->reg_prev->reg_next = s->reg_next;
    else if (s_registry == s) s_registry = s->reg_next;
    if (s->reg_next) s->reg_next->reg_prev = s->reg_prev;
    s->reg_prev = s->reg_next = NULL;
}

// Reserve the region: everything that is free now except 'keep' bytes
extern "C" void DS_InitPixelHeap(size_t keep)
{
    if (s_ph_base) return;
    size_t freeb = DS_FreeMem();
    if (freeb <= keep + 256 * 1024) return;
    size_t size = (freeb - keep) & ~(size_t)31;
    while (size > 256 * 1024) {
        s_ph_base = (Uint8 *)memalign(32, size);
        if (s_ph_base) break;
        size -= 64 * 1024;
    }
    if (!s_ph_base) return;
    s_ph_size = (Uint32)size;
}

static inline Uint32 ph_need(size_t bytes) { return (Uint32)((bytes + sizeof(PHBlock) + 31) & ~(size_t)31); }

static void ph_compact(void)
{
    s_compactions++;
    Uint8 *cursor = s_ph_base;
    PHBlock *prev = NULL;
    for (PHBlock *b = s_ph_head; b; ) {
        PHBlock *next = b->next;
        PHBlock *dst = (PHBlock *)cursor;
        if (dst != b) {
            DSPixBuf *o = b->owner;
            o->olddata = o->data;
            memmove(dst, b, b->size);
            o->data = (Uint8 *)dst + sizeof(PHBlock);
            o->blk = dst;
        }
        if (prev) prev->next = dst; else s_ph_head = dst;
        dst->next = next;
        prev = dst;
        cursor += dst->size;
        b = next;
    }
    // fix every surface that points into a moved buffer
    for (SDL_Surface *s = s_registry; s; s = s->reg_next) {
        DSPixBuf *o = s->buf;
        if (!o || !o->olddata) continue;
        ptrdiff_t off = (Uint8 *)s->pixels - (Uint8 *)o->olddata;
        if (s->pal) s->pal = (Uint16 *)((Uint8 *)o->data + ((Uint8 *)s->pal - (Uint8 *)o->olddata));
        s->pixels = (Uint8 *)o->data + off;
    }
    for (PHBlock *b = s_ph_head; b; b = b->next) b->owner->olddata = NULL;
}

// first fit; returns NULL when no gap is big enough
static PHBlock *ph_fit(Uint32 need)
{
    Uint8 *start = s_ph_base;
    PHBlock *prev = NULL;
    for (PHBlock *b = s_ph_head; ; b = b->next) {
        Uint8 *end = b ? (Uint8 *)b : s_ph_base + s_ph_size;
        if ((Uint32)(end - start) >= need) {
            PHBlock *nb = (PHBlock *)start;
            nb->next = b;
            nb->size = need;
            if (prev) prev->next = nb; else s_ph_head = nb;
            return nb;
        }
        if (!b) return NULL;
        start = (Uint8 *)b + b->size;
        prev = b;
    }
}

static PHBlock *ph_alloc(size_t bytes)
{
    if (!s_ph_base) return NULL;
    Uint32 need = ph_need(bytes);
    if (need > s_ph_size - s_ph_used) return NULL;
    PHBlock *b = ph_fit(need);
    if (!b) {
        ph_compact();
        b = ph_fit(need);
    }
    if (b) s_ph_used += need;
    return b;
}

static void ph_free(PHBlock *blk)
{
    PHBlock *prev = NULL;
    for (PHBlock *b = s_ph_head; b; prev = b, b = b->next) {
        if (b == blk) {
            if (prev) prev->next = b->next; else s_ph_head = b->next;
            s_ph_used -= b->size;
            return;
        }
    }
}

static DSPixBuf *buf_new(size_t bytes)
{
    if (bytes == 0) bytes = 4;
    DSPixBuf *b = (DSPixBuf *)malloc(sizeof(DSPixBuf));
    if (!b) return NULL;
    b->refcount = 1;
    b->pool = (int)bytes;
    b->olddata = NULL;
    b->spans = NULL;
    b->span_builds = 0;
    b->blk = ph_alloc(bytes);
    if (b->blk) {
        b->blk->owner = b;
        b->data = (Uint8 *)b->blk + sizeof(PHBlock);
    } else {
        s_fallbacks++;
        s_fallback_live += bytes;
        b->data = memalign(32, bytes); // region full (or absent): normal heap
        if (!b->data) { free(b); return NULL; }
    }
    s_pix_live += bytes;
    if (s_pix_live > s_pix_peak) {
        s_pix_peak = s_pix_live;
#ifdef DS_HOST
        extern void DS_SnapshotPeak(void);
        DS_SnapshotPeak();
#endif
    }
    return b;
}

static void spans_free(DSPixBuf *b); // opaque run tables (see below)

static void buf_release(DSPixBuf *b)
{
    if (!b) return;
    if (--b->refcount <= 0) {
        spans_free(b);
        s_pix_live -= (size_t)b->pool;
        if (b->blk) ph_free(b->blk);
        else { s_fallback_live -= (size_t)b->pool; free(b->data); }
        free(b);
    }
}

static int s_alloc_npal = 256; // palette entries to allocate for the next S8 surface
static SDL_Surface *g_screen = NULL;
static inline SDL_Surface *g_screen_ptr(void) { return g_screen; }

static SDL_Surface *surf_alloc(int kind, int w, int h, int pw, int ph,
                               int xnum, int xden, int ynum, int yden, bool allocpix)
{
    SDL_Surface *s = (SDL_Surface *)calloc(1, sizeof(SDL_Surface));
    if (!s) { SDL_SetError("out of memory (surface)"); return NULL; }
    s->kind = kind;
    init_format(&s->fmt, kind);
    s->format = &s->fmt;
    s->w = w; s->h = h;
    s->pw = pw; s->ph = ph;
    s->xnum = xnum; s->xden = xden; s->ynum = ynum; s->yden = yden;
    s->alpha = 255;
    s->refcount = 1;
    s->clip_rect.x = 0; s->clip_rect.y = 0; s->clip_rect.w = w; s->clip_rect.h = h;
    int bpp = kind == DSK_RGB24 ? 3 : (kind == DSK_S16 ? 2 : 1);
    s->pitch = (Uint16)(((pw * bpp) + 3) & ~3);
    if (kind == DSK_S16) s->pitch = (Uint16)(pw * 2 + ((pw & 1) ? 2 : 0));
    if (allocpix) {
        int npal = s_alloc_npal;
        s_alloc_npal = 256;
        s->npal = kind == DSK_S8 ? npal : 0;
        s->buf = buf_new((size_t)s->pitch * ph + (kind == DSK_S8 ? npal * 2 : 0));
        if (!s->buf) {
            free(s);
            SDL_SetError("out of memory (%dx%d pixels)", pw, ph);
            DS_ReportOOM(pw * ph * bpp);
            return NULL;
        }
        s->pixels = s->buf->data;
        if (kind == DSK_S8) s->pal = (Uint16 *)((Uint8 *)s->pixels + s->pitch * ph);
    }
    reg_add(s);
    return s;
}

// scale used for surfaces in the logical space
static void pick_scale(int w, int h, int *num, int *den)
{
    if (w > 0 && h > 0 && (w % 32) == 0 && (h % 32) == 0 && !(w == 640 && h == 480)) {
        *num = 13; *den = 32;
    } else {
        *num = 2; *den = 5;
    }
}

// scale for the next SDL_CreateRGBSurface (0: automatic)
static int s_next_num = 0, s_next_den = 1;
extern "C" void DS_SetNextSurfaceScale(int num, int den) { s_next_num = num; s_next_den = den; }

extern "C" void DS_SetNextPaletteSize(int n) { s_alloc_npal = n < 1 ? 1 : (n > 256 ? 256 : n); }

extern "C" SDL_Surface *DS_CreateScaled(int kind, int w, int h, int num, int den)
{
    int pw = ceil_div(w * num, den);
    int ph = ceil_div(h * num, den);
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;
    return surf_alloc(kind, w, h, pw, ph, num, den, num, den, true);
}

extern "C" SDL_Surface *SDL_CreateRGBSurface(Uint32 flags, int width, int height, int depth,
                                             Uint32, Uint32, Uint32, Uint32)
{
    if (depth == 24 || (flags & SDL_DSFULLRES))
        return surf_alloc(DSK_RGB24, width, height, width, height, 1, 1, 1, 1, true);

    int num, den;
    pick_scale(width, height, &num, &den);
    if (s_next_num) {
        num = s_next_num; den = s_next_den;
        s_next_num = 0;
    }
    SDL_Surface *s = DS_CreateScaled(DSK_S16, width, height, num, den);
#ifdef DS_HOST
    if (s && getenv("SMW_MEMLOG")) printf("MEM create %7d %dx%d\n", (int)(s->pitch * s->ph), width, height);
#endif
    if (s) memset(s->pixels, 0, (size_t)s->pitch * s->ph);
    return s;
}

// Menu backdrop on the hardware background layer (see DS_DrawBackdrop): a
// copy of the darkened backdrop in bank B, valid until bank B (game map
// background, world map surfaces) or the backdrop itself is written again.
static SDL_Surface *s_mbg_vram = NULL;  // 256x192 RGB555 in bank B (BG2)
static SDL_Surface *s_mbg_src = NULL;   // the backdrop it is a copy of
static bool s_mbg_valid = false;

// Shaded background cache (see shade_patch): bumped on any write to the
// background surface the cached patches were computed from.
static const void *s_shade_bgpix = NULL;
static unsigned s_shade_gen = 0;
static inline void shade_note_write(const void *pixels)
{
    if (pixels == s_shade_bgpix) s_shade_gen++;
}

// Static base images (world map, see DS_BlitStatic): write counters of the
// images used as a frame base, to know when a buffer still holds them.
#define STATIC_TRACK 4
static const void *s_static_pix[STATIC_TRACK];
static unsigned s_static_gen[STATIC_TRACK];
static inline void static_note_write(const void *pixels)
{
    for (int i = 0; i < STATIC_TRACK; i++)
        if (pixels == s_static_pix[i]) s_static_gen[i]++;
}

static inline void mbg_note_write(const void *pixels)
{
    if (!s_mbg_valid) return;
    uintptr_t p = (uintptr_t)pixels;
    if (p - (uintptr_t)s_mbg_vram->pixels < 0x20000u ||
        p - (uintptr_t)s_mbg_src->pixels < (uintptr_t)s_mbg_src->pitch * s_mbg_src->ph)
        s_mbg_valid = false;
}

// A 640x480 logical RGB555 surface whose pixels live in a free VRAM bank
// (DS_VRAMSlot). Only 16/32 bit writes ever touch it (VRAM ignores 8 bit
// writes), see -fno-tree-loop-distribute-patterns in the Makefile.
extern "C" SDL_Surface *DS_CreateVRAMSurface(int slot)
{
    void *p = DS_VRAMSlot(slot);
    if (!p) return NULL;
    SDL_Surface *s = surf_alloc(DSK_S16, 640, 480, 256, 192, 2, 5, 2, 5, false);
    if (!s) return NULL;
    s->pitch = 512;
    s->pixels = p;
    s->buf = NULL;
    mbg_note_write(p);
    shade_note_write(p);
    static_note_write(p);
    Uint32 *w = (Uint32 *)p;
    for (int i = 0; i < 256 * 192 / 2; i++) w[i] = 0;
    return s;
}

static void world_vram_check(void *addr, size_t bytes); // see DS_ScreenSetSingleBuffer

// A scaled RGB555 surface of any logical size placed at a fixed VRAM address
// (used by the world map, whose surfaces only exist while no game runs).
extern "C" SDL_Surface *DS_CreateVRAMSurfaceAt(void *addr, size_t maxbytes, int w, int h)
{
    if (!addr) return NULL;
    int num, den;
    pick_scale(w, h, &num, &den);
    if (s_next_num) { // DS_SetNextSurfaceScale
        num = s_next_num; den = s_next_den;
        s_next_num = 0;
    }
    int pw = ceil_div(w * num, den), ph = ceil_div(h * num, den);
    SDL_Surface *s = surf_alloc(DSK_S16, w, h, pw, ph, num, den, num, den, false);
    if (!s) return NULL;
    if ((size_t)s->pitch * ph > maxbytes) { SDL_FreeSurface(s); return NULL; }
    s->pixels = addr;
    s->buf = NULL;
    world_vram_check(addr, (size_t)s->pitch * s->ph);
    mbg_note_write(addr);
    shade_note_write(addr);
    static_note_write(addr);
    Uint32 *p = (Uint32 *)addr;
    for (int i = 0; i < s->pitch * ph / 4; i++) p[i] = 0;
    return s;
}

extern "C" void SDL_FreeSurface(SDL_Surface *s)
{
    if (!s) return;
    if (--s->refcount > 0) return;
    if (s == DS_GetScreen()) return;
    if (s_nwatch || s_defer_on) watch_write_slow(s, true);
    if (s == s_mbg_src) { s_mbg_valid = false; s_mbg_src = NULL; }
    buf_release(s->buf);
    reg_remove(s);
    free(s);
}

extern "C" int SDL_LockSurface(SDL_Surface *) { return 0; }
extern "C" void SDL_UnlockSurface(SDL_Surface *) {}

// Key of a surface expressed in its own pixel representation
static Uint32 key_for_kind(int kind, SDL_Surface *s, Uint32 rgb555key)
{
    if (kind == DSK_S8) {
        // index of the palette entry equal to the key colour (converter puts
        // transparent pixels at index 0)
        for (int i = 0; i < s->npal; i++)
            if (s->pal[i] == rgb555key) return (Uint32)i;
        return 0xffff; // no match
    }
    return rgb555key;
}

extern "C" int SDL_SetColorKey(SDL_Surface *s, Uint32 flag, Uint32 key)
{
    if (!s) return -1;
    if (flag == 0) {
        s->colorkeyed = 0;
        return 0;
    }
    s->colorkeyed = 1;
    if (s->kind == DSK_RGB24) {
        s->key = key & 0xffffff;
    } else {
        // keys are given in RGB555 (SDL_MapRGB on a scaled surface); all
        // stored colours carry the opaque bit 15
        s->key = key_for_kind(s->kind, s, (key & 0x7fff) | 0x8000);
        s->fmt.colorkey = (key & 0x7fff) | 0x8000;
    }
    return 0;
}

extern "C" int SDL_SetAlpha(SDL_Surface *s, Uint32 flag, Uint8 alpha)
{
    if (!s) return -1;
    s->alpha = (flag & SDL_SRCALPHA) ? alpha : 255;
    s->fmt.alpha = s->alpha;
    return 0;
}

// Promote a S8 surface to S16 in place (it is about to be drawn into)
static void promote_to_s16(SDL_Surface *s)
{
    if (s->kind != DSK_S8) return;
    watch_write(s);
    mbg_note_write(s->pixels);
    int pitch = s->pw * 2 + ((s->pw & 1) ? 2 : 0);
    DSPixBuf *nb = buf_new((size_t)pitch * s->ph);
    if (!nb) { DS_ReportOOM(pitch * s->ph); return; }
    Uint16 *d = (Uint16 *)nb->data;
    for (int y = 0; y < s->ph; y++) {
        Uint8 *sr = (Uint8 *)s->pixels + y * s->pitch;
        Uint16 *dr = (Uint16 *)((Uint8 *)d + y * pitch);
        for (int x = 0; x < s->pw; x++) dr[x] = s->pal[sr[x]];
    }
    Uint32 key555 = s->fmt.colorkey;
    buf_release(s->buf);
    s->buf = nb;
    s->pixels = nb->data;
    s->pal = NULL;
    s->pitch = (Uint16)pitch;
    s->kind = DSK_S16;
    Uint8 bpp = 16;
    s->fmt.BitsPerPixel = bpp; s->fmt.BytesPerPixel = 2; s->fmt.Aloss = DSK_S16;
    if (s->colorkeyed) s->key = key555;
}

// ---------------------------------------------------------------------------
// downscaling full resolution RGB24 surfaces (area average with colour key)
// ---------------------------------------------------------------------------
extern "C" SDL_Surface *DS_ScaleSurfaceTo(SDL_Surface *src, int num, int den)
{
    SDL_Surface *d = DS_CreateScaled(DSK_S16, src->w, src->h, num, den);
    if (!d) return NULL;
#ifdef DS_HOST
    if (getenv("SMW_MEMLOG")) printf("MEM scale %7d %dx%d\n", (int)(d->pitch * d->ph), src->w, src->h);
#endif
    const Uint8 *sp = (const Uint8 *)src->pixels;
    Uint32 key = src->key;
    bool keyed = src->colorkeyed != 0;
    Uint16 key555 = keyed ? rgb555(key & 0xff, (key >> 8) & 0xff, (key >> 16) & 0xff) : 0xfc1f;
    if (!keyed) key555 = 0xfc1f;

    for (int py = 0; py < d->ph; py++) {
        int y0 = ceil_div(py * den, num), y1 = ceil_div((py + 1) * den, num);
        if (y1 > src->h) y1 = src->h;
        Uint16 *drow = (Uint16 *)((Uint8 *)d->pixels + py * d->pitch);
        for (int px = 0; px < d->pw; px++) {
            int x0 = ceil_div(px * den, num), x1 = ceil_div((px + 1) * den, num);
            if (x1 > src->w) x1 = src->w;
            unsigned r = 0, g = 0, b = 0, n = 0, tot = 0;
            for (int y = y0; y < y1; y++) {
                const Uint8 *row = sp + y * src->pitch;
                for (int x = x0; x < x1; x++) {
                    const Uint8 *p = row + x * 3;
                    tot++;
                    if (keyed && (Uint32)(p[0] | (p[1] << 8) | (p[2] << 16)) == key) continue;
                    r += p[0]; g += p[1]; b += p[2]; n++;
                }
            }
            Uint16 out;
            if (tot == 0 || n * 5 < tot * 2) {
                out = key555;
            } else {
                out = rgb555((Uint8)(r / n), (Uint8)(g / n), (Uint8)(b / n));
                if (keyed && out == key555) out ^= 0x20;
            }
            drow[px] = out;
        }
    }
    if (keyed) {
        d->colorkeyed = 1;
        d->key = key555;
        d->fmt.colorkey = key555;
    }
    d->alpha = src->alpha;
    return DS_Compact(d);
}

// Convert a S16 surface to S8 when it uses at most 255 colours (+ the key).
// Returns the surface to use (the original one is freed when converted).
extern "C" SDL_Surface *DS_Compact(SDL_Surface *s)
{
    if (!s || s->kind != DSK_S16 || (s->buf && s->buf->refcount > 1)) return s;
    Uint16 pal[256];
    int n = 0;
    // slot 0 is reserved for the colour key (or unused)
    Uint16 key = s->colorkeyed ? (Uint16)s->key : 0xffff;
    pal[n++] = s->colorkeyed ? key : 0;
    // small open addressing hash: colour -> index
    static Uint16 hkey[1024];
    static Uint8 hval[1024];
    static Uint8 hused[1024];
    memset(hused, 0, sizeof(hused));
    for (int y = 0; y < s->ph; y++) {
        const Uint16 *row = (const Uint16 *)((const Uint8 *)s->pixels + y * s->pitch);
        for (int x = 0; x < s->pw; x++) {
            Uint16 c = row[x];
            if (c == key) continue;
            unsigned h = (c * 2654435761u) >> 22;
            while (hused[h] && hkey[h] != c) h = (h + 1) & 1023;
            if (!hused[h]) {
                if (n >= 256) return s;
                hused[h] = 1; hkey[h] = c; hval[h] = (Uint8)n;
                pal[n++] = c;
            }
        }
    }
    s_alloc_npal = n;
    SDL_Surface *d = surf_alloc(DSK_S8, s->w, s->h, s->pw, s->ph, s->xnum, s->xden, s->ynum, s->yden, true);
    if (!d) return s;
    memcpy(d->pal, pal, n * 2);
    for (int y = 0; y < s->ph; y++) {
        const Uint16 *row = (const Uint16 *)((const Uint8 *)s->pixels + y * s->pitch);
        Uint8 *drow = (Uint8 *)d->pixels + y * d->pitch;
        for (int x = 0; x < s->pw; x++) {
            Uint16 c = row[x];
            if (c == key) { drow[x] = 0; continue; }
            unsigned h = (c * 2654435761u) >> 22;
            while (hkey[h] != c) h = (h + 1) & 1023;
            drow[x] = hval[h];
        }
    }
    d->alpha = s->alpha;
    d->fmt.alpha = s->alpha;
    if (s->colorkeyed) {
        d->colorkeyed = 1;
        d->key = 0;
        d->fmt.colorkey = key;
    }
    SDL_FreeSurface(s);
    return d;
}

extern "C" SDL_Surface *DS_ScaleSurface(SDL_Surface *src)
{
    int num, den;
    pick_scale(src->w, src->h, &num, &den);
    if ((src->w % 32) || (src->h % 32)) {
        if ((src->w % 16) == 0 && (src->h % 16) == 0 && !(src->w == 640 && src->h == 480)) {
            num = 6; den = 16;
        } else {
            num = 2; den = 5;
        }
    }
    return DS_ScaleSurfaceTo(src, num, den);
}

// A second surface sharing pixels with src, mapped to a different logical size
extern "C" SDL_Surface *DS_CreateView(SDL_Surface *src, int logw, int logh)
{
    if (!src || logw <= 0 || logh <= 0) return NULL;
    SDL_Surface *v = (SDL_Surface *)malloc(sizeof(SDL_Surface));
    if (!v) return NULL;
    *v = *src;
    reg_add(v);
    v->format = &v->fmt;
    v->refcount = 1;
    v->w = logw; v->h = logh;
    v->clip_rect.x = 0; v->clip_rect.y = 0; v->clip_rect.w = logw; v->clip_rect.h = logh;
    // physical = logical * num / den  ->  scale by src->w / logw
    v->xnum = src->xnum * src->w; v->xden = src->xden * logw;
    v->ynum = src->ynum * src->h; v->yden = src->yden * logh;
    // reduce
    for (int k = 2; k <= 64; k++) {
        while ((v->xnum % k) == 0 && (v->xden % k) == 0) { v->xnum /= k; v->xden /= k; }
        while ((v->ynum % k) == 0 && (v->yden % k) == 0) { v->ynum /= k; v->yden /= k; }
    }
    if (v->buf) v->buf->refcount++;
    return v;
}

static SDL_Surface *share_surface(SDL_Surface *s)
{
    SDL_Surface *v = (SDL_Surface *)malloc(sizeof(SDL_Surface));
    if (!v) return NULL;
    *v = *s;
    reg_add(v);
    v->format = &v->fmt;
    v->refcount = 1;
    if (v->buf) v->buf->refcount++;
    return v;
}

extern "C" SDL_Surface *SDL_DisplayFormat(SDL_Surface *s)
{
    if (!s) return NULL;
    if (s->kind == DSK_RGB24) return DS_ScaleSurface(s);
    return share_surface(s);
}

extern "C" SDL_Surface *SDL_DisplayFormatAlpha(SDL_Surface *s) { return SDL_DisplayFormat(s); }
extern "C" SDL_Surface *SDL_ConvertSurface(SDL_Surface *s, SDL_PixelFormat *, Uint32) { return SDL_DisplayFormat(s); }

// ---------------------------------------------------------------------------
// blitting
// ---------------------------------------------------------------------------
static inline int floordiv64(Sint64 a, Sint64 b)
{
    Sint64 q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
    return (int)q;
}

// floor(a / B) with a compile time divisor: the compiler turns it into a
// multiplication (the ARM9 has no divide instruction)
template <int B> static inline int floordiv_c(int a)
{
    int q = a / B;
    if (q * B != a && a < 0) q--;
    return q;
}

// floor(a / b) for b > 0 with 32 bit arithmetic; the divisors used by the
// usual scales (2/5 screen, 13/32 tiles, 6/16 previews...) are constants
static inline int floordiv32(int a, int b)
{
    switch (b) {
    case 5: return floordiv_c<5>(a);
    case 8: return floordiv_c<8>(a);
    case 10: return floordiv_c<10>(a);
    case 16: return floordiv_c<16>(a);
    case 20: return floordiv_c<20>(a);
    case 32: return floordiv_c<32>(a);
    case 64: return floordiv_c<64>(a);
    case 128: return floordiv_c<128>(a);
    default: {
        int q = a / b;
        if ((a % b) != 0 && a < 0) q--;
        return q;
    }
    }
}

// first destination pixel whose centre is >= logical coordinate a
// (all scale terms are <= 64 and coordinates within +-32767: fits in 32 bit)
static inline int dst_pix(int a, int num, int den)
{
    // ceil((2*a*num - den) / (2*den))
    if (num <= 64 && den <= 64)
        return -floordiv32(-(2 * a * num - den), 2 * den);
    return -floordiv64(-(2LL * a * num - den), 2LL * den);
}

static inline int src_floor(int a, int num, int den)
{
    if (num <= 64) return floordiv32(a * num, den);
    return floordiv64((Sint64)a * num, den);
}
static inline int src_ceil(int a, int num, int den)
{
    if (num <= 64) return -floordiv32(-(a * num), den);
    return -floordiv64(-(Sint64)a * num, den);
}
// first physical pixel whose centre is at or after logical position a:
// ceil(a * num / den - 1/2)
static inline int src_cfirst(int a, int num, int den)
{
    return dst_pix(a, num, den); // same formula (32 bit, constant divisors)
}

static inline bool small_scale(const SDL_Surface *s)
{
    return s->xnum <= 64 && s->xden <= 64 && s->ynum <= 64 && s->yden <= 64;
}

#define MAXSPAN 1024
static Uint16 s_xtab[MAXSPAN];

static inline Uint16 blend555(Uint16 s, Uint16 d, unsigned a5)
{
    // common alphas without multiplications (exact per channel, no carries)
    if (a5 == 16) return (Uint16)((((s & 0x7BDE) + (d & 0x7BDE)) >> 1) | 0x8000);
    if (a5 == 8) return (Uint16)(((d & 0x7FFF) - ((d >> 2) & 0x1CE7) + ((s >> 2) & 0x1CE7)) | 0x8000);
    if (a5 == 24) return (Uint16)(((s & 0x7FFF) - ((s >> 2) & 0x1CE7) + ((d >> 2) & 0x1CE7)) | 0x8000);
    Uint32 S = (s | ((Uint32)s << 16)) & 0x03E07C1F;
    Uint32 D = (d | ((Uint32)d << 16)) & 0x03E07C1F;
    Uint32 R = ((S * a5 + D * (32 - a5)) >> 5) & 0x03E07C1F;
    return (Uint16)(R | (R >> 16) | 0x8000);
}

// ---------------------------------------------------------------------------
// Screen composition.
// The screen is two 256x192 RGB555 overlay buffers (BG3, double buffered).
// During a game the pre-rendered map background is shown by the hardware on
// BG2 instead of being copied every frame: pixels of the overlay with bit 15
// clear are transparent. Only the areas drawn two frames ago are cleared.
// Frames that don't start with the background keep SDL semantics: the screen
// persists (the shown frame is copied first, unless the first draw covers the
// whole screen with an opaque image, as every menu does).
// ---------------------------------------------------------------------------
struct DRect { Sint16 x0, y0, x1, y1; };
#define MAXDIRTY 640
static Uint16 *s_fb[2];
static int s_render = 0;                 // buffer being drawn
static int s_frame_mode = 0;             // 0 untouched, 1 background frame, 2 normal
static DRect s_dirty[2][MAXDIRTY];
static int s_ndirty[2];
static bool s_full[2] = {true, true};    // buffer content unknown: full clear
// background shown under the frame being drawn / the frame on screen
static SDL_Surface *s_cur_bg = NULL, *s_disp_bg = NULL;
static int s_cur_bgx = 0, s_cur_bgy = 0, s_disp_bgx = 0, s_disp_bgy = 0;

static bool s_single = false;            // single buffer: only bank A is used
static bool s_world = false;             // world map open: banks B and C hold its surfaces
// per buffer: the static base it holds (DS_BlitStatic)
struct StaticBase { const void *pix; unsigned gen; int sx, sy, sw, sh, dx, dy, dw, dh; bool valid; };
static StaticBase s_sbase[2];
static bool s_static_drawing = false; // drawing the base itself: not dirty
static Uint16 *s_fb1_normal = NULL;      // second buffer outside of the world map
static bool s_nodraw = false;            // frame skip: drop all drawing to the screen

extern "C" void DS_SetNoDraw(bool on) { s_nodraw = on; }

extern "C" void DS_ScreenSetBuffers(void *a, void *b)
{
    s_fb[0] = (Uint16 *)a;
    s_fb[1] = (Uint16 *)b;
    s_render = 0;
}

// World map open: its first surface takes bank B (game background) and the
// start of bank C. The screen stays double buffered with the second buffer in
// the free end of bank C (DS_WorldBackBuffer); drawing straight into the shown
// buffer flickered on hardware (the map was redrawn over the players/menus).
// Should a VRAM surface ever reach that buffer, single buffering is used.
static void world_single_buffer(void)
{
    kept_reset(0); kept_reset(1);
    s_sbase[0].valid = s_sbase[1].valid = false;
    s_single = true;
    s_render = 0;
    s_full[0] = s_full[1] = true;
    DS_ShowBuffer(s_fb[0]);
    if (g_screen_ptr()) g_screen_ptr()->pixels = s_fb[s_render];
}

// a VRAM surface overlapping the world map back buffer: single buffering
static void world_vram_check(void *addr, size_t bytes)
{
    if (!s_world || s_single) return;
    Uint8 *b0 = (Uint8 *)s_fb[1], *b1 = b0 + 256 * 192 * 2;
    Uint8 *p0 = (Uint8 *)addr, *p1 = p0 + bytes;
    if (p0 < b1 && b0 < p1) world_single_buffer();
}

extern "C" void DS_ScreenSetSingleBuffer(bool on)
{
    if (on == s_world) return;
    s_world = on;
    kept_reset(0); kept_reset(1);
    s_sbase[0].valid = s_sbase[1].valid = false;
    s_full[0] = s_full[1] = true;
    if (on) {
        // show bank A without the game background right away: B and the
        // start of C are about to be overwritten by the world map surfaces
        s_disp_bg = s_cur_bg = NULL;
        DS_ShowBuffer(s_fb[0]);
        s_render = 1;
        s_fb1_normal = s_fb[1];
        Uint16 *back = (Uint16 *)DS_WorldBackBuffer();
        if (back) s_fb[1] = back;
        else world_single_buffer();
    } else {
        if (s_fb1_normal) s_fb[1] = s_fb1_normal;
        s_single = false;
    }
    if (g_screen_ptr()) g_screen_ptr()->pixels = s_fb[s_render];
}

static void fb_copy(Uint16 *dst, const Uint16 *src)
{
    Uint32 *d = (Uint32 *)dst;
    const Uint32 *s = (const Uint32 *)src;
    for (int i = 0; i < 256 * 192 / 2; i += 8) {
        Uint32 a = s[i], b = s[i + 1], c = s[i + 2], e = s[i + 3];
        Uint32 f = s[i + 4], g = s[i + 5], h = s[i + 6], k = s[i + 7];
        d[i] = a; d[i + 1] = b; d[i + 2] = c; d[i + 3] = e;
        d[i + 4] = f; d[i + 5] = g; d[i + 6] = h; d[i + 7] = k;
    }
}

// n zero words, 8 per iteration (32 bit stores only: VRAM)
static inline void clear_words(Uint32 *w, int n)
{
    for (; n >= 8; n -= 8, w += 8) {
        w[0] = 0; w[1] = 0; w[2] = 0; w[3] = 0;
        w[4] = 0; w[5] = 0; w[6] = 0; w[7] = 0;
    }
    for (; n > 0; n--) *w++ = 0;
}

static void fb_clear_rect(Uint16 *fb, int x0, int y0, int x1, int y1)
{
    for (int y = y0; y < y1; y++) {
        Uint16 *row = fb + y * 256;
        int x = x0;
        if ((x & 1) && x < x1) row[x++] = 0;
        int n = (x1 - x) >> 1;
        clear_words((Uint32 *)(row + x), n);
        x += n * 2;
        if (x < x1) row[x] = 0;
    }
}

static inline bool is_screen(SDL_Surface *s) { return s == g_screen_ptr(); }

// first draw of a frame into the screen
static void screen_touch(bool full_opaque_cover)
{
    if (s_frame_mode != 0) return;
    s_frame_mode = 2;
    s_full[s_render] = true;
    s_sbase[s_render].valid = false;
    kept_reset(s_render);
    if (full_opaque_cover) {
        s_cur_bg = NULL;
        return;
    }
    // keep what is on screen (SDL single buffer semantics)
    if (!s_single) fb_copy(s_fb[s_render], s_fb[1 - s_render]);
    s_cur_bg = s_disp_bg;
    s_cur_bgx = s_disp_bgx;
    s_cur_bgy = s_disp_bgy;
}

static bool s_sticky_drawing = false; // drawing a retained blit: kept, not dirty
static void kept_after_clear(bool game);
static void watch_blit(SDL_Surface *src, SDL_Surface *dst);

static inline void mark_dirty(int x0, int y0, int x1, int y1)
{
    if ((s_frame_mode != 1 && s_frame_mode != 3) || s_full[s_render] || s_static_drawing || s_sticky_drawing) return;
    int n = s_ndirty[s_render];
    if (n >= MAXDIRTY) { s_full[s_render] = true; return; }
    DRect &r = s_dirty[s_render][n];
    r.x0 = (Sint16)x0; r.y0 = (Sint16)y0; r.x1 = (Sint16)x1; r.y1 = (Sint16)y1;
    s_ndirty[s_render] = n + 1;
}

// Game frame: the map background is shown by the hardware, offset by the
// screen shake (logical pixels). Must be the first thing drawn in the frame.
static bool begin_bg_frame(SDL_Surface *bg, int shakex, int shakey, bool game)
{
    if (s_nodraw) return true; // skipped frame: nothing is drawn
    if (s_frame_mode != 0 || !bg || bg->pw != 256 || bg->ph != 192 || bg->kind != DSK_S16)
        return false; // caller draws the background the normal way
    Uint16 *fb = s_fb[s_render];
    if (s_full[s_render]) {
        clear_words((Uint32 *)fb, 256 * 192 / 2);
    } else {
        for (int i = 0; i < s_ndirty[s_render]; i++) {
            DRect &r = s_dirty[s_render][i];
            fb_clear_rect(fb, r.x0, r.y0, r.x1, r.y1);
        }
    }
#ifdef DS_HOST
    {
        extern unsigned g_stat_px_clear;
        if (s_full[s_render]) g_stat_px_clear += 256 * 192;
        else for (int i = 0; i < s_ndirty[s_render]; i++) {
            DRect &r = s_dirty[s_render][i];
            g_stat_px_clear += (r.x1 - r.x0) * (r.y1 - r.y0);
        }
    }
#endif
    kept_after_clear(game); // before the dirty list is dropped
    s_ndirty[s_render] = 0;
    s_full[s_render] = false;
    s_frame_mode = 1;
    s_sbase[s_render].valid = false;
    s_cur_bg = bg;
    // logical shake -> physical (2/5, rounded towards the pixel centres)
    s_cur_bgx = dst_pix(shakex, 2, 5);
    s_cur_bgy = dst_pix(shakey, 2, 5);
    s_defer_on = game;
#ifdef DS_HOST
    if (getenv("SMW_NODEFER")) s_defer_on = false;
#endif
    return true;
}

extern "C" bool DS_BeginBackgroundFrame(SDL_Surface *bg, int shakex, int shakey)
{
    return begin_bg_frame(bg, shakex, shakey, true);
}

// Menus: the (opaque, full screen) backdrop drawn at the start of every menu
// frame is shown by the hardware on BG2 instead of being copied to the screen
// 60 times per second. Returns false when the caller must draw it normally
// (world map open: bank B holds the world map, or something was drawn first).
extern "C" bool DS_DrawBackdrop(SDL_Surface *src)
{
    if (s_single || s_world || s_frame_mode != 0 || !src || src->w != 640 || src->h != 480)
        return false;
    if (src->colorkeyed || ((src->flags & SDL_SRCALPHA) && src->alpha != 255))
        return false;
    if (s_nodraw) return true; // skipped frame: nothing is drawn
    if (!s_mbg_vram) {
        s_mbg_vram = DS_CreateVRAMSurface(0);
        if (!s_mbg_vram) return false;
    }
    if (!s_mbg_valid || s_mbg_src != src) {
        s_mbg_valid = false;
        SDL_UpperBlit(src, NULL, s_mbg_vram, NULL);
        s_mbg_src = src;
        s_mbg_valid = true;
    }
    return begin_bg_frame(s_mbg_vram, 0, 0, false);
}

// A frame based on a large opaque image (the world map): the first thing
// drawn, src rect -> dst rect (logical, same size), black outside dst rect.
// When the buffer about to be drawn already holds that same base (same image,
// unchanged since, same rects) only the areas drawn over it last time in this
// buffer are copied again instead of the whole screen. Returns false when the
// caller must draw it normally.
ITCM_CODE static void mapped_blit(SDL_Surface *src, int sx, int sy, int sw, int sh,
                        SDL_Surface *dst, int dx, int dy, int dw, int dh,
                        int cx0, int cy0, int cx1, int cy1);

static void static_fill_black(int lx0, int ly0, int lx1, int ly1)
{
    if (lx0 >= lx1 || ly0 >= ly1) return;
    SDL_Rect r = {(Sint16)lx0, (Sint16)ly0, (Uint16)(lx1 - lx0), (Uint16)(ly1 - ly0)};
    SDL_FillRect(g_screen_ptr(), &r, 0);
}

// logical area [lx0,lx1)x[ly0,ly1) of the screen from the base (with the
// black borders around the map)
static void static_draw_area(SDL_Surface *src, const StaticBase &b, int lx0, int ly0, int lx1, int ly1)
{
    SDL_Surface *scr = g_screen_ptr();
    int mx0 = b.dx, my0 = b.dy, mx1 = b.dx + b.dw, my1 = b.dy + b.dh;
    // black parts (outside of the map)
    static_fill_black(lx0, ly0, lx1, ly0 < my0 ? (ly1 < my0 ? ly1 : my0) : ly0);
    static_fill_black(lx0, ly0 > my1 ? ly0 : my1, lx1, ly1);
    int cy0 = ly0 > my0 ? ly0 : my0, cy1 = ly1 < my1 ? ly1 : my1;
    if (cy0 < cy1) {
        static_fill_black(lx0, cy0, lx1 < mx0 ? lx1 : mx0, cy1);
        static_fill_black(lx0 > mx1 ? lx0 : mx1, cy0, lx1, cy1);
        int cx0 = lx0 > mx0 ? lx0 : mx0, cx1 = lx1 < mx1 ? lx1 : mx1;
        // same source offset as the whole map: the same pixels end up there
        if (cx0 < cx1)
            mapped_blit(src, b.sx, b.sy, b.sw, b.sh, scr, b.dx, b.dy, b.dw, b.dh, cx0, cy0, cx1, cy1);
    }
}

extern "C" bool DS_BlitStatic(SDL_Surface *src, SDL_Rect *srcrect, SDL_Rect *dstrect)
{
    if (s_nodraw) return true; // skipped frame: nothing is drawn
    if (s_frame_mode != 0 || !src || src->kind != DSK_S16 || src->colorkeyed || src->alpha < 250 ||
        srcrect->w != dstrect->w || srcrect->h != dstrect->h)
        return false;
    // write counter of this image
    int t = -1;
    for (int i = 0; i < STATIC_TRACK; i++) if (s_static_pix[i] == src->pixels) t = i;
    if (t < 0) {
        static int s_next_track = 0;
        t = s_next_track;
        s_next_track = (s_next_track + 1) % STATIC_TRACK;
        s_static_pix[t] = src->pixels;
        s_static_gen[t]++;
    }
    StaticBase nb = {src->pixels, s_static_gen[t], srcrect->x, srcrect->y, srcrect->w, srcrect->h,
                     dstrect->x, dstrect->y, dstrect->w, dstrect->h, true};
    kept_reset(s_render);
    StaticBase &b = s_sbase[s_render];
    bool same = b.valid && !s_full[s_render] && b.pix == nb.pix && b.gen == nb.gen &&
                b.sx == nb.sx && b.sy == nb.sy && b.sw == nb.sw && b.sh == nb.sh &&
                b.dx == nb.dx && b.dy == nb.dy && b.dw == nb.dw && b.dh == nb.dh;
    s_frame_mode = 3;
    s_cur_bg = NULL;
    s_static_drawing = true;
    if (same) {
        for (int i = 0; i < s_ndirty[s_render]; i++) {
            DRect &r = s_dirty[s_render][i];
            // physical rect -> the logical rect covering exactly those pixels
            static_draw_area(src, nb, (5 * r.x0) / 2, (5 * r.y0) / 2, (5 * r.x1) / 2, (5 * r.y1) / 2);
        }
    } else {
        static_draw_area(src, nb, 0, 0, 640, 480);
    }
    s_static_drawing = false;
    s_ndirty[s_render] = 0;
    s_full[s_render] = false;
    b = nb;
    return true;
}

// End of frame: what to show. Returns false when nothing was drawn (keep the
// current buffer on screen). Swaps the buffers otherwise.
static void defer_flush(void);
#ifdef DS_HOST
static const char *s_flush_why = "";
#define FLUSH_WHY(w) (s_flush_why = (w))
#else
#define FLUSH_WHY(w) ((void)0)
#endif
extern "C" bool DS_ScreenEndFrame(void **shown, SDL_Surface **bg, int *bgx, int *bgy)
{
    if (s_defer_on) { FLUSH_WHY("end"); defer_flush(); }
    if (s_frame_mode == 0) return false;
    *shown = s_fb[s_render];
    *bg = s_cur_bg;
    *bgx = s_cur_bgx;
    *bgy = s_cur_bgy;
    s_disp_bg = s_cur_bg;
    s_disp_bgx = s_cur_bgx;
    s_disp_bgy = s_cur_bgy;
    if (!s_single) s_render = 1 - s_render;
    g_screen_ptr()->pixels = s_fb[s_render];
    s_frame_mode = 0;
    return true;
}

// transparent overlay pixels take the background colour before blending
static void fill_from_bg(Uint16 *drow, int jx0, int jy, int span)
{
    const Uint16 *bgrow = NULL;
    int by = jy - s_cur_bgy;
    if (s_cur_bg && by >= 0 && by < 192)
        bgrow = (const Uint16 *)((const Uint8 *)s_cur_bg->pixels + by * s_cur_bg->pitch);
    for (int i = 0; i < span; i++) {
        if (drow[i] & 0x8000) continue;
        int bx = jx0 + i - s_cur_bgx;
        drow[i] = (bgrow && bx >= 0 && bx < 256) ? (Uint16)(bgrow[bx] | 0x8000) : 0x8000;
    }
}

static inline Uint16 under_px(Uint16 d, const Uint16 *bgrow, int bx)
{
    if (d & 0x8000) return d;
    return (bgrow && (unsigned)bx < 256u) ? (Uint16)(bgrow[bx] | 0x8000) : (Uint16)0x8000;
}

// tiny single colour surface (the converter stores flat images as a few pixels)
// ---------------------------------------------------------------------------
// Opaque runs of keyed RGB555 images (moving platforms...): built once per
// image, they let identity blits copy whole runs 32 bits at a time and skip
// the transparent pixels without reading them. Dropped when the image is
// written to; an image rewritten again and again stops getting them.
// ---------------------------------------------------------------------------
struct DSSpans {
    Uint16 key, ph, pitch, kind;
    Uint16 mono, monoval;   // every opaque pixel has the same value monoval
    Uint16 rows[1];   // ph + 1 run indices, then the runs: (x0, x1) pairs
};
#define SPANS_MAX_BUILDS 3
#define SPANS_MAX_RUNS 2048
#define SPANS_BUDGET (64 * 1024)   // all run tables together (normal heap)
static size_t s_spans_bytes = 0;

static inline const Uint16 *spans_runs(const DSSpans *sp) { return sp->rows + sp->ph + 1; }
static inline size_t spans_size(const DSSpans *sp) { return sizeof(DSSpans) + (sp->ph + 1) * 2 + sp->rows[sp->ph] * 4; }

static void spans_free(DSPixBuf *b)
{
    if (!b->spans) return;
    s_spans_bytes -= spans_size((const DSSpans *)b->spans);
    free(b->spans);
    b->spans = NULL;
}

static inline void spans_note_write(SDL_Surface *dst)
{
    DSPixBuf *b = dst->buf;
    if (b && b->spans) spans_free(b);
}

static inline unsigned span_px(const SDL_Surface *s, const Uint8 *row, int x)
{
    return s->kind == DSK_S8 ? row[x] : ((const Uint16 *)row)[x];
}

// keyed 8 bit (palette index key) or RGB555 images in RAM
static const DSSpans *spans_get(SDL_Surface *s)
{
    DSPixBuf *b = s->buf;
    if (!b || (s->kind != DSK_S16 && s->kind != DSK_S8) || !s->colorkeyed) return NULL;
    unsigned key = s->kind == DSK_S8 ? (s->key & 0xff) : (s->key & 0xffff);
    DSSpans *sp = (DSSpans *)b->spans;
    if (sp) {
        if (sp->key == key && sp->ph == s->ph && sp->pitch == s->pitch && sp->kind == s->kind) return sp;
        spans_free(b);
    }
    if (b->span_builds >= SPANS_MAX_BUILDS || s->ph > 1024) return NULL;
    b->span_builds++;
    int pw = s->pw, ph = s->ph, nruns = 0;
    bool mono = true;
    unsigned first = 0x10000;
    for (int y = 0; y < ph; y++) {
        const Uint8 *row = (const Uint8 *)s->pixels + y * s->pitch;
        for (int x = 0; x < pw;) {
            while (x < pw && span_px(s, row, x) == key) x++;
            if (x >= pw) break;
            while (x < pw) {
                unsigned v = span_px(s, row, x);
                if (v == key) break;
                if (first == 0x10000) first = v; else if (v != first) mono = false;
                x++;
            }
            nruns++;
        }
    }
    size_t bytes = sizeof(DSSpans) + (ph + 1) * 2 + nruns * 4;
    // 8 bit images: only one colour shapes (shades); budget for all tables
    if (nruns > SPANS_MAX_RUNS || (s->kind == DSK_S8 && !(mono && first != 0x10000)) ||
        s_spans_bytes + bytes > SPANS_BUDGET) {
        b->span_builds = SPANS_MAX_BUILDS;
        return NULL;
    }
    sp = (DSSpans *)malloc(bytes);
    if (!sp) return NULL;
    s_spans_bytes += bytes;
    sp->key = (Uint16)key; sp->ph = (Uint16)ph; sp->pitch = (Uint16)s->pitch; sp->kind = (Uint16)s->kind;
    sp->mono = mono && first != 0x10000;
    sp->monoval = (Uint16)(first & 0xffff);
    Uint16 *runs = sp->rows + ph + 1;
    int n = 0;
    for (int y = 0; y < ph; y++) {
        sp->rows[y] = (Uint16)n;
        const Uint8 *row = (const Uint8 *)s->pixels + y * s->pitch;
        for (int x = 0; x < pw;) {
            while (x < pw && span_px(s, row, x) == key) x++;
            if (x >= pw) break;
            int x0 = x;
            while (x < pw && span_px(s, row, x) != key) x++;
            runs[2 * n] = (Uint16)x0; runs[2 * n + 1] = (Uint16)x;
            n++;
        }
    }
    sp->rows[ph] = (Uint16)n;
    b->spans = sp;
    return sp;
}

// Translucent one colour shapes over the hardware background (scoreboard
// shades): where nothing is drawn on the overlay the result is the shade
// colour blended with the background, which only changes with the background
// (or its shake offset). Those pixels are kept per shape and position.
struct ShadePatch {
    const SDL_Surface *src;
    const void *bgpix;
    unsigned gen;
    Uint16 c;
    Sint16 jx0, jy0, w, h, bgx, bgy;
    Uint8 a5, used;
    Uint16 *pix;
};
#define SHADE_SLOTS 4           // the scoreboard boxes
#define SHADE_MAX_PIXELS 2048   // largest box: 64 x 24
static ShadePatch s_shade[SHADE_SLOTS];
// fixed storage: allocating during games fragmented the heap
static Uint16 s_shade_buf[SHADE_SLOTS][SHADE_MAX_PIXELS];
static Uint8 s_shade_clock = 0;

static const Uint16 *shade_patch(const SDL_Surface *src, Uint16 c, unsigned a5,
                                 int jx0, int jy0, int w, int h)
{
    if (!s_cur_bg || w * h > SHADE_MAX_PIXELS) return NULL;
    if (s_cur_bg->pixels != s_shade_bgpix) {
        // another background: drop all patches
        s_shade_bgpix = s_cur_bg->pixels;
        s_shade_gen++;
    }
    ShadePatch *victim = &s_shade[0];
    for (int k = 0; k < SHADE_SLOTS; k++) {
        ShadePatch &e = s_shade[k];
        if (e.pix && e.src == src && e.bgpix == s_shade_bgpix && e.gen == s_shade_gen &&
            e.c == c && e.a5 == a5 && e.jx0 == jx0 && e.jy0 == jy0 && e.w == w && e.h == h &&
            e.bgx == s_cur_bgx && e.bgy == s_cur_bgy) {
            e.used = ++s_shade_clock;
            return e.pix;
        }
        if ((Uint8)(s_shade_clock - e.used) > (Uint8)(s_shade_clock - victim->used)) victim = &e;
    }
    ShadePatch &e = *victim;
    e.pix = s_shade_buf[&e - s_shade];
    for (int y = 0; y < h; y++) {
        int by = jy0 + y - s_cur_bgy;
        const Uint16 *bgrow = by >= 0 && by < 192 ? (const Uint16 *)((const Uint8 *)s_cur_bg->pixels + by * s_cur_bg->pitch) : NULL;
        Uint16 *prow = e.pix + y * w;
        for (int x = 0; x < w; x++) prow[x] = blend555(c, under_px(0, bgrow, jx0 + x - s_cur_bgx), a5);
    }
    e.src = src; e.bgpix = s_shade_bgpix; e.gen = s_shade_gen; e.c = c; e.a5 = (Uint8)a5;
    e.jx0 = (Sint16)jx0; e.jy0 = (Sint16)jy0; e.w = (Sint16)w; e.h = (Sint16)h;
    e.bgx = (Sint16)s_cur_bgx; e.bgy = (Sint16)s_cur_bgy; e.used = ++s_shade_clock;
    return e.pix;
}

// d[i] = s[i] | opaque, 32 bit accesses wherever possible (also when the two
// rows are one pixel apart on the word grid: pairs assembled from 2 words,
// never reading past s[n - 1])
static inline void copy_or16(Uint16 *d, const Uint16 *s, int n)
{
    if (n <= 0) return;
    if ((uintptr_t)d & 2) { *d++ = *s++ | 0x8000; n--; }
    Uint32 *d32 = (Uint32 *)d;
    int pairs = n >> 1;
    if (((uintptr_t)s & 2) == 0) {
        const Uint32 *s32 = (const Uint32 *)s;
        for (int k = 0; k < pairs; k++) d32[k] = s32[k] | 0x80008000u;
    } else {
        const Uint32 *sa = (const Uint32 *)(s - 1);
        if (pairs > 0 && 2 * pairs == n) pairs--;
        Uint32 prev = sa[0];
        for (int k = 0; k < pairs; k++) {
            Uint32 next = sa[k + 1];
            d32[k] = (prev >> 16) | (next << 16) | 0x80008000u;
            prev = next;
        }
    }
    for (int i = pairs * 2; i < n; i++) d[i] = s[i] | 0x8000;
}

static bool is_uniform(SDL_Surface *s)
{
    if (s->pw * s->ph > 16) return false;
    for (int y = 0; y < s->ph; y++)
        for (int x = 0; x < s->pw; x++) {
            bool same;
            if (s->kind == DSK_S8) same = ((Uint8 *)s->pixels)[y * s->pitch + x] == ((Uint8 *)s->pixels)[0];
            else if (s->kind == DSK_S16) same = ((Uint16 *)((Uint8 *)s->pixels + y * s->pitch))[x] == ((Uint16 *)s->pixels)[0];
            else return false;
            if (!same) return false;
        }
    return true;
}

// Generic mapped blit. Logical source rect (sx,sy,sw,sh) is drawn onto the
// logical destination rect (dx,dy,dw,dh) clipped to [cx0,cx1)x[cy0,cy1).
ITCM_CODE static void mapped_blit(SDL_Surface *src, int sx, int sy, int sw, int sh,
                        SDL_Surface *dst, int dx, int dy, int dw, int dh,
                        int cx0, int cy0, int cx1, int cy1)
{
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    if (s_nwatch || s_defer_on) watch_blit(src, dst);
    mbg_note_write(dst->pixels);
    shade_note_write(dst->pixels);
    static_note_write(dst->pixels);
    spans_note_write(dst);
    if (dst->kind == DSK_S8) {
        // A single colour source covering the whole 8 bit destination (e.g.
        // the menu shade drawn over the menu backdrop) only changes colours:
        // apply it to the palette instead of converting the image to 16 bit.
        if (is_uniform(src) && !src->colorkeyed &&
            dx <= cx0 && dy <= cy0 && dx + dw >= cx1 && dy + dh >= cy1 &&
            cx0 <= 0 && cy0 <= 0 && cx1 >= dst->w && cy1 >= dst->h &&
            (!dst->buf || dst->buf->refcount == 1)) {
            Uint16 c = src->kind == DSK_S8 ? src->pal[((Uint8 *)src->pixels)[0]] : ((Uint16 *)src->pixels)[0];
            unsigned a5s = (src->alpha + 4) >> 3;
            for (int i = 0; i < dst->npal; i++) {
                if (dst->colorkeyed && (Uint32)i == dst->key) continue;
                dst->pal[i] = src->alpha < 250 ? blend555(c, dst->pal[i], a5s) : c;
            }
            return;
        }
        promote_to_s16(dst);
    }

    bool to_screen = is_screen(dst);
    if (to_screen && s_frame_mode == 0) {
        bool cover = dx <= 0 && dy <= 0 && dx + dw >= dst->w && dy + dh >= dst->h &&
                     cx0 <= 0 && cy0 <= 0 && cx1 >= dst->w && cy1 >= dst->h &&
                     !src->colorkeyed && src->alpha >= 250;
        screen_touch(cover);
    }

    // logical destination span after clipping
    int lx0 = dx > cx0 ? dx : cx0, lx1 = (dx + dw) < cx1 ? (dx + dw) : cx1;
    int ly0 = dy > cy0 ? dy : cy0, ly1 = (dy + dh) < cy1 ? (dy + dh) : cy1;
    if (lx0 >= lx1 || ly0 >= ly1) return;

    int jx0 = dst_pix(lx0, dst->xnum, dst->xden), jx1 = dst_pix(lx1, dst->xnum, dst->xden);
    int jy0 = dst_pix(ly0, dst->ynum, dst->yden), jy1 = dst_pix(ly1, dst->ynum, dst->yden);
    if (jx0 < 0) jx0 = 0;
    if (jy0 < 0) jy0 = 0;
    if (jx1 > dst->pw) jx1 = dst->pw;
    if (jy1 > dst->ph) jy1 = dst->ph;
    if (jx0 >= jx1 || jy0 >= jy1) return;
    int span = jx1 - jx0;
    if (span > MAXSPAN) span = MAXSPAN;
    if (to_screen) mark_dirty(jx0, jy0, jx0 + span, jy1);
#ifdef DS_HOST
    {
        extern int g_ds_frames;
        static int s_blitlog = getenv("SMW_BLITLOG") ? atoi(getenv("SMW_BLITLOG")) : -1;
        if (to_screen && g_ds_frames == s_blitlog)
            fprintf(stderr, "BLIT src %dx%d kind %d a %d k %d  s %d,%d %dx%d -> %d,%d  phys %d,%d-%d,%d%s\n", src->w, src->h, src->kind, src->alpha, src->colorkeyed,
                    sx, sy, sw, sh, dx, dy, jx0, jy0, jx0 + span, jy1, s_sticky_drawing ? " sticky" : "");
    }
    {
        extern unsigned g_stat_px_screen, g_stat_px_other, g_stat_blits;
        if (to_screen) g_stat_px_screen += span * (jy1 - jy0); else g_stat_px_other += span * (jy1 - jy0);
        g_stat_blits++;
    }
#endif

    // source clamp range (physical) of the logical source rect
    // A physical pixel belongs to the source rect when its centre is inside:
    // the pixels straddling the edge of a sheet cell are mostly the
    // neighbouring cell (e.g. the small cloud right under the big one in
    // cloud.png). Cells too thin to hold a centre keep the covering pixels.
    // Rows only: columns keep the covering range, a narrower one broke the
    // identity (straight copy) path whenever the source was off the pixel grid.
    int smx0 = src_floor(sx, src->xnum, src->xden), smx1 = src_ceil(sx + sw, src->xnum, src->xden) - 1;
    int smy0 = src_cfirst(sy, src->ynum, src->yden), smy1 = src_cfirst(sy + sh, src->ynum, src->yden) - 1;
    if (smy0 > smy1) { smy0 = src_floor(sy, src->ynum, src->yden); smy1 = src_ceil(sy + sh, src->ynum, src->yden) - 1; }
    if (smx0 < 0) smx0 = 0;
    if (smy0 < 0) smy0 = 0;
    if (smx1 > src->pw - 1) smx1 = src->pw - 1;
    if (smy1 > src->ph - 1) smy1 = src->ph - 1;
    if (smx0 > smx1 || smy0 > smy1) return;

    bool keyed = src->colorkeyed != 0;
    unsigned a5 = (src->alpha + 4) >> 3;
    bool blend = src->alpha < 250;
    if (a5 == 0) return;
    // blending onto the overlay: transparent pixels show the background
    bool bgfill = blend && to_screen && s_cur_bg != NULL;

    // translucent single colour (scoreboard shades...): no source sampling
    if (blend && dst->kind == DSK_S16 && (src->kind == DSK_S8 || src->kind == DSK_S16) && is_uniform(src)) {
        Uint16 c;
        if (src->kind == DSK_S8) {
            unsigned ix = ((const Uint8 *)src->pixels)[0];
            if (keyed && ix == src->key) return;
            c = src->pal[ix];
        } else {
            c = ((const Uint16 *)src->pixels)[0];
            if (keyed && c == (Uint16)src->key) return;
        }
        for (int jy = jy0; jy < jy1; jy++) {
            Uint16 *drow = (Uint16 *)((Uint8 *)dst->pixels + jy * dst->pitch) + jx0;
            const Uint16 *bgrow = NULL;
            int bxo = 0;
            if (bgfill) {
                int by = jy - s_cur_bgy;
                if (by >= 0 && by < 192) bgrow = (const Uint16 *)((const Uint8 *)s_cur_bg->pixels + by * s_cur_bg->pitch);
                bxo = jx0 - s_cur_bgx;
                for (int i = 0; i < span; i++) drow[i] = blend555(c, under_px(drow[i], bgrow, bxo + i), a5);
            } else {
                for (int i = 0; i < span; i++) drow[i] = blend555(c, drow[i], a5);
            }
        }
        return;
    }

    // ---- column mapping: src phys x for each destination column ----
    // For a plain blit (no stretch) the terms reduce to small integers and
    // 32 bit arithmetic is enough; same scale on both sides gives step 1.
    bool fast = sw == dw && sh == dh && small_scale(src) && small_scale(dst) &&
                sx - dx > -16384 && sx - dx < 16384 && sy - dy > -16384 && sy - dy < 16384;
    bool ident = false;
    int xbase = 0;
    if (fast) {
        int D = 2 * dst->xnum * src->xden;
        int N = (2 * jx0 + 1) * dst->xden * src->xnum + 2 * (sx - dx) * dst->xnum * src->xnum;
        int stepN = 2 * dst->xden * src->xnum;
        int q = floordiv32(N, D), r = N - q * D;
        if (stepN == D && q >= smx0 && q + span - 1 <= smx1) {
            ident = true;
            xbase = q;
        } else {
            int sq = stepN / D, sr = stepN % D;
            for (int i = 0; i < span; i++) {
                int v = q;
                if (v < smx0) v = smx0; else if (v > smx1) v = smx1;
                s_xtab[i] = (Uint16)v;
                q += sq; r += sr;
                if (r >= D) { r -= D; q++; }
            }
        }
    } else {
        Sint64 D = 2LL * dst->xnum * dw * src->xden;
        Sint64 N = (2LL * sx * dst->xnum * dw + ((2LL * jx0 + 1) * dst->xden - 2LL * dx * dst->xnum) * sw) * src->xnum;
        Sint64 stepN = 2LL * dst->xden * sw * src->xnum;
        Sint64 q = N / D, r = N % D;
        if (r < 0) { r += D; q--; }
        Sint64 sq = stepN / D, sr = stepN % D;
        for (int i = 0; i < span; i++) {
            int v = (int)q;
            if (v < smx0) v = smx0; else if (v > smx1) v = smx1;
            s_xtab[i] = (Uint16)v;
            q += sq; r += sr;
            if (r >= D) { r -= D; q++; }
        }
    }

#ifdef DS_VERIFY_BLIT
    if (fast) {
        // check the fast column mapping against the exact 64 bit formula
        Sint64 D = 2LL * dst->xnum * dw * src->xden;
        Sint64 N = (2LL * sx * dst->xnum * dw + ((2LL * jx0 + 1) * dst->xden - 2LL * dx * dst->xnum) * sw) * src->xnum;
        Sint64 stepN = 2LL * dst->xden * sw * src->xnum;
        for (int i = 0; i < span; i++) {
            int v = floordiv64(N + stepN * i, D);
            if (v < smx0) v = smx0; else if (v > smx1) v = smx1;
            int got = ident ? xbase + i : s_xtab[i];
            if (got != v) { fprintf(stderr, "BLIT X MISMATCH i=%d got %d want %d\n", i, got, v); abort(); }
        }
    }
#endif
    // opaque runs for identity blits of keyed RGB555 images
    const DSSpans *sp = (ident && keyed && dst->kind == DSK_S16 &&
                         (src->kind == DSK_S16 || (src->kind == DSK_S8 && blend)))
                        ? spans_get(src) : NULL;
    // translucent images only when all opaque pixels share one colour
    // (scoreboard shades): that colour is blended over the opaque runs
    if (sp && blend && !sp->mono) sp = NULL;
    const Uint16 *patch = NULL;
#ifdef DS_HOST
    static const bool s_noshade = getenv("SMW_NOSHADECACHE") != NULL; // test: compare
    if (sp && blend && bgfill && !s_noshade)
#else
    if (sp && blend && bgfill)
#endif
        patch = shade_patch(src, src->kind == DSK_S8 ? src->pal[sp->monoval] : (Uint16)sp->monoval,
                            a5, jx0, jy0, span, jy1 - jy0);

    // ---- row mapping (incremental, exact) ----
    int qy, ry, sqy, sry, Dy;
    if (fast) {
        Dy = 2 * dst->ynum * src->yden;
        int Ny = (2 * jy0 + 1) * dst->yden * src->ynum + 2 * (sy - dy) * dst->ynum * src->ynum;
        int stepNy = 2 * dst->yden * src->ynum;
        qy = floordiv32(Ny, Dy); ry = Ny - qy * Dy;
        sqy = stepNy / Dy; sry = stepNy % Dy;
    } else {
        // stretch blits are rare: compute the row with 64 bit math per row
        Dy = 0; qy = ry = sqy = sry = 0;
    }
    Sint64 Dy64 = 1, Ny64 = 0, stepNy64 = 0;
    if (!fast) {
        Dy64 = 2LL * dst->ynum * dh * src->yden;
        Ny64 = (2LL * sy * dst->ynum * dh + ((2LL * jy0 + 1) * dst->yden - 2LL * dy * dst->ynum) * sh) * src->ynum;
        stepNy64 = 2LL * dst->yden * sh * src->ynum;
    }

    for (int jy = jy0; jy < jy1; jy++) {
        int syp;
        if (fast) {
            syp = qy;
            qy += sqy; ry += sry;
            if (ry >= Dy) { ry -= Dy; qy++; }
        } else {
            syp = floordiv64(Ny64, Dy64);
            Ny64 += stepNy64;
        }
        if (syp < smy0) syp = smy0; else if (syp > smy1) syp = smy1;
#ifdef DS_VERIFY_BLIT
        {
            Sint64 vD = 2LL * dst->ynum * dh * src->yden;
            Sint64 vN = (2LL * sy * dst->ynum * dh + ((2LL * jy0 + 1) * dst->yden - 2LL * dy * dst->ynum) * sh) * src->ynum;
            Sint64 vS = 2LL * dst->yden * sh * src->ynum;
            int want = floordiv64(vN + vS * (Sint64)(jy - jy0), vD);
            if (want < smy0) want = smy0; else if (want > smy1) want = smy1;
            if (want != syp) { fprintf(stderr, "BLIT Y MISMATCH jy=%d got %d want %d\n", jy, syp, want); abort(); }
        }
#endif

        if (dst->kind == DSK_S16) {
            Uint16 *drow = (Uint16 *)((Uint8 *)dst->pixels + jy * dst->pitch) + jx0;
            // blending onto the overlay: transparent pixels use the background
            // colour underneath, read in the same pass
            const Uint16 *bgrow = NULL;
            int bxo = 0;
            if (bgfill) {
                int by = jy - s_cur_bgy;
                if (by >= 0 && by < 192) bgrow = (const Uint16 *)((const Uint8 *)s_cur_bg->pixels + by * s_cur_bg->pitch);
                bxo = jx0 - s_cur_bgx;
            }
#define UNDER(i) (bgfill ? under_px(drow[i], bgrow, bxo + (i)) : drow[i])
            if (src->kind == DSK_S16) {
                const Uint16 *srow = (const Uint16 *)((const Uint8 *)src->pixels + syp * src->pitch);
                if (ident) {
                    const Uint16 *s0 = srow + xbase;
                    if (!keyed && !blend) {
                        // 32 bit copy, also when the rows are a pixel apart
                        copy_or16(drow, s0, span);
                    } else if (!blend && sp) {
                        // copy the opaque runs of this row inside the span
                        const Uint16 *runs = spans_runs(sp);
                        int lo = xbase, hi = xbase + span;
                        for (int r = sp->rows[syp], re = sp->rows[syp + 1]; r < re; r++) {
                            int a = runs[2 * r], b = runs[2 * r + 1];
                            if (b <= lo) continue;
                            if (a >= hi) break;
                            if (a < lo) a = lo;
                            if (b > hi) b = hi;
                            copy_or16(drow + (a - xbase), srow + a, b - a);
                        }
                    } else if (!blend) {
                        Uint16 key = (Uint16)src->key;
                        for (int i = 0; i < span; i++) {
                            Uint16 p = s0[i];
                            if (p != key) drow[i] = p | 0x8000;
                        }
                    } else if (sp) {
                        Uint16 c = (Uint16)sp->monoval;
                        const Uint16 *runs = spans_runs(sp);
                        int lo = xbase, hi = xbase + span;
                        for (int r = sp->rows[syp], re = sp->rows[syp + 1]; r < re; r++) {
                            int a = runs[2 * r], b = runs[2 * r + 1];
                            if (b <= lo) continue;
                            if (a >= hi) break;
                            if (a < lo) a = lo;
                            if (b > hi) b = hi;
                            if (patch) {
                                const Uint16 *prow = patch + (jy - jy0) * span;
                                for (int i = a - xbase; i < b - xbase; i++) {
                                    Uint16 d = drow[i];
                                    drow[i] = (d & 0x8000) ? blend555(c, d, a5) : prow[i];
                                }
                            } else {
                                for (int i = a - xbase; i < b - xbase; i++) drow[i] = blend555(c, UNDER(i), a5);
                            }
                        }
                    } else {
                        Uint16 key = keyed ? (Uint16)src->key : 0xffff;
                        for (int i = 0; i < span; i++) {
                            Uint16 p = s0[i];
                            if (p != key) drow[i] = blend555(p, UNDER(i), a5);
                        }
                    }
                } else if (!keyed && !blend) {
                    for (int i = 0; i < span; i++) drow[i] = srow[s_xtab[i]] | 0x8000;
                } else if (!blend) {
                    Uint16 key = (Uint16)src->key;
                    for (int i = 0; i < span; i++) {
                        Uint16 p = srow[s_xtab[i]];
                        if (p != key) drow[i] = p | 0x8000;
                    }
                } else {
                    Uint16 key = keyed ? (Uint16)src->key : 0xffff;
                    for (int i = 0; i < span; i++) {
                        Uint16 p = srow[s_xtab[i]];
                        if (p != key) drow[i] = blend555(p, UNDER(i), a5);
                    }
                }
            } else if (src->kind == DSK_S8) {
                const Uint8 *srow = (const Uint8 *)src->pixels + syp * src->pitch;
                const Uint16 *pal = src->pal;
                if (ident) {
                    const Uint8 *s0 = srow + xbase;
                    if (!keyed && !blend) {
                        for (int i = 0; i < span; i++) drow[i] = pal[s0[i]];
                    } else if (sp) {
                        // opaque runs: no key tests (blend: one colour shape)
                        const Uint16 *runs = spans_runs(sp);
                        Uint16 c = pal[sp->monoval];
                        int lo = xbase, hi = xbase + span;
                        for (int r = sp->rows[syp], re = sp->rows[syp + 1]; r < re; r++) {
                            int a = runs[2 * r], b = runs[2 * r + 1];
                            if (b <= lo) continue;
                            if (a >= hi) break;
                            if (a < lo) a = lo;
                            if (b > hi) b = hi;
                            if (blend && patch) {
                                const Uint16 *prow = patch + (jy - jy0) * span;
                                for (int i = a - xbase; i < b - xbase; i++) {
                                    Uint16 d = drow[i];
                                    drow[i] = (d & 0x8000) ? blend555(c, d, a5) : prow[i];
                                }
                            } else if (blend) {
                                for (int i = a - xbase; i < b - xbase; i++) drow[i] = blend555(c, UNDER(i), a5);
                            } else {
                                for (int i = a - xbase; i < b - xbase; i++) drow[i] = pal[s0[i]];
                            }
                        }
                    } else if (!blend) {
                        unsigned key = src->key;
                        for (int i = 0; i < span; i++) {
                            unsigned p = s0[i];
                            if (p != key) drow[i] = pal[p];
                        }
                    } else {
                        unsigned key = keyed ? src->key : 0xffff;
                        for (int i = 0; i < span; i++) {
                            unsigned p = s0[i];
                            if (p != key) drow[i] = blend555(pal[p], UNDER(i), a5);
                        }
                    }
                } else if (!keyed && !blend) {
                    for (int i = 0; i < span; i++) drow[i] = pal[srow[s_xtab[i]]];
                } else if (!blend) {
                    unsigned key = src->key;
                    for (int i = 0; i < span; i++) {
                        unsigned p = srow[s_xtab[i]];
                        if (p != key) drow[i] = pal[p];
                    }
                } else {
                    unsigned key = keyed ? src->key : 0xffff;
                    for (int i = 0; i < span; i++) {
                        unsigned p = srow[s_xtab[i]];
                        if (p != key) drow[i] = blend555(pal[p], UNDER(i), a5);
                    }
                }
            } else { // RGB24 source (rare: unconverted surfaces)
                if (bgfill) fill_from_bg(drow, jx0, jy, span);
                const Uint8 *srow = (const Uint8 *)src->pixels + syp * src->pitch;
                for (int i = 0; i < span; i++) {
                    const Uint8 *p = srow + (ident ? xbase + i : s_xtab[i]) * 3;
                    Uint32 raw = p[0] | (p[1] << 8) | (p[2] << 16);
                    if (keyed && raw == src->key) continue;
                    Uint16 c = rgb555(p[0], p[1], p[2]);
                    drow[i] = blend ? blend555(c, drow[i], a5) : c;
                }
            }
        } else { // RGB24 destination
            Uint8 *drow = (Uint8 *)dst->pixels + jy * dst->pitch + jx0 * 3;
            for (int i = 0; i < span; i++) {
                Uint8 r, g, b;
                int x = ident ? xbase + i : s_xtab[i];
                if (src->kind == DSK_RGB24) {
                    const Uint8 *p = (const Uint8 *)src->pixels + syp * src->pitch + x * 3;
                    Uint32 raw = p[0] | (p[1] << 8) | (p[2] << 16);
                    if (keyed && raw == src->key) continue;
                    r = p[0]; g = p[1]; b = p[2];
                } else {
                    Uint16 c;
                    if (src->kind == DSK_S16) {
                        c = ((const Uint16 *)((const Uint8 *)src->pixels + syp * src->pitch))[x];
                        if (keyed && c == src->key) continue;
                    } else {
                        Uint8 idx = ((const Uint8 *)src->pixels + syp * src->pitch)[x];
                        if (keyed && idx == src->key) continue;
                        c = src->pal[idx];
                    }
                    r = (c & 31) << 3; g = ((c >> 5) & 31) << 3; b = ((c >> 10) & 31) << 3;
                }
                drow[i * 3] = r; drow[i * 3 + 1] = g; drow[i * 3 + 2] = b;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Retained blits (game frames).
// The map blocks are drawn every frame, mostly at the same place with the
// same image. Each overlay buffer remembers the blocks it holds ("kept"
// blits). A block drawn again identically into a buffer that still holds it,
// with nothing drawn over or under it since, is neither cleared nor drawn.
// Everything drawn in a game frame is deferred to the end of the frame, so
// that the kept areas that changed can be cleared before anything is drawn
// there; the rest is then drawn in the original order. The blits between
// DS_StickyBegin and DS_StickyEnd (map blocks, front layer) can be kept. Only blits that don't read the screen (no blending) are
// kept. Any other access to the screen, or a write to an image used by a
// deferred or kept blit, first draws what is deferred.
// ---------------------------------------------------------------------------
struct DeferOp {
    SDL_Surface *src;
    const void *skey;       // surface pixel buffer (srckey)
    Uint32 key;             // colour key at the time of the blit
    Sint16 sx, sy, w, h, dx, dy, cx0, cy0, cx1, cy1;
    DRect r;                // screen pixels written
    Uint8 alpha, keyed, sticky;
    Sint16 match;           // kept entry reused (not drawn), -1: draw
};
struct KeptBlit {
    SDL_Surface *src;
    const void *skey;
    Uint32 key;
    Sint16 sx, sy, w, h, dx, dy;
    DRect r;
    Uint8 keyed, valid, used;
};
#define MAXDEFER 256
#define MAXKEPT 160
#define MAXWATCH 16
#define MAXPEND 64
static DeferOp s_defer[MAXDEFER];
static int s_ndefer = 0;
static KeptBlit s_kept[2][MAXKEPT];
static int s_nkept[2] = {0, 0};
static DRect s_crect[MAXKEPT + MAXDEFER];  // kept areas to clear
static int s_kwalk = 0;                    // next kept entry expected
static int s_nsticky = 0;
static bool s_sticky_mark = false;         // blits now are blocks (DS_StickyBegin)
static bool s_replaying = false;
static const void *s_watch[MAXWATCH];      // images of the kept blits
static const void *s_pend[MAXPEND];        // images of the deferred blits
static int s_npend = 0, s_lastpend = 0;

static inline const void *srckey(const SDL_Surface *s) { return s->buf ? (const void *)s->buf : s->pixels; }

static void kept_invalidate(const void *k)
{
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < s_nkept[b]; i++)
            if (s_kept[b][i].skey == k) s_kept[b][i].valid = 0;
}

static void watch_rebuild(void)
{
    s_nwatch = 0;
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < s_nkept[b]; i++) {
            const void *k = s_kept[b][i].skey;
            int j = 0;
            while (j < s_nwatch && s_watch[j] != k) j++;
            if (j == s_nwatch && s_nwatch < MAXWATCH) s_watch[s_nwatch++] = k;
        }
}

static void kept_reset(int b)
{
    s_nkept[b] = 0;
    watch_rebuild();
}

// coarse 16x16 pixel cell map of the screen (12 rows of 16 bits)
static inline Uint16 cell_bits(const DRect &r) { return (Uint16)((0xffffu << (r.x0 >> 4)) & (0xffffu >> (15 - ((r.x1 - 1) >> 4)))); }
static inline void grid_add(Uint16 *g, const DRect &r)
{
    Uint16 m = cell_bits(r);
    for (int y = r.y0 >> 4; y <= (r.y1 - 1) >> 4; y++) g[y] |= m;
}
static inline bool grid_hit(const Uint16 *g, const DRect &r)
{
    Uint16 m = cell_bits(r);
    for (int y = r.y0 >> 4; y <= (r.y1 - 1) >> 4; y++) if (g[y] & m) return true;
    return false;
}
static inline bool rect_overlap(const DRect &a, const DRect &b)
{
    return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

// Start of a frame in buffer s_render, after the areas drawn last time in it
// were cleared: the kept blits partly cleared are no longer intact. Other
// frames (menus) don't keep anything: the kept areas are cleared.
static void kept_after_clear(bool game)
{
    int b = s_render;
    KeptBlit *K = s_kept[b];
    int n = s_nkept[b];
    if (s_full[b] || !game) {
        if (!s_full[b])
            for (int i = 0; i < n; i++) fb_clear_rect(s_fb[b], K[i].r.x0, K[i].r.y0, K[i].r.x1, K[i].r.y1);
        if (n) kept_reset(b);
    } else if (n) {
        Uint16 g[12] = {0};
        int nd = s_ndirty[b];
        for (int i = 0; i < nd; i++) grid_add(g, s_dirty[b][i]);
        for (int k = 0; k < n; k++) {
            K[k].used = 0;
            if (!K[k].valid || !grid_hit(g, K[k].r)) continue;
            for (int i = 0; i < nd; i++)
                if (rect_overlap(K[k].r, s_dirty[b][i])) {
#ifdef DS_HOST
                    if (getenv("SMW_KEEPLOG2")) fprintf(stderr, "INV block %d,%d by %d,%d-%d,%d\n", K[k].r.x0, K[k].r.y0, s_dirty[b][i].x0, s_dirty[b][i].y0, s_dirty[b][i].x1, s_dirty[b][i].y1);
#endif
                    K[k].valid = 0; break; }
        }
    }
    s_ndefer = 0;
    s_npend = 0;
    s_nsticky = 0;
    s_kwalk = 0;
}

// screen pixels written by a blit (exactly as mapped_blit computes them)
static bool blit_rect(int dx, int dy, int w, int h, int cx0, int cy0, int cx1, int cy1, DRect *r)
{
    SDL_Surface *dst = g_screen;
    int lx0 = dx > cx0 ? dx : cx0, lx1 = (dx + w) < cx1 ? (dx + w) : cx1;
    int ly0 = dy > cy0 ? dy : cy0, ly1 = (dy + h) < cy1 ? (dy + h) : cy1;
    if (lx0 >= lx1 || ly0 >= ly1) return false;
    int jx0 = dst_pix(lx0, dst->xnum, dst->xden), jx1 = dst_pix(lx1, dst->xnum, dst->xden);
    int jy0 = dst_pix(ly0, dst->ynum, dst->yden), jy1 = dst_pix(ly1, dst->ynum, dst->yden);
    if (jx0 < 0) jx0 = 0;
    if (jy0 < 0) jy0 = 0;
    if (jx1 > dst->pw) jx1 = dst->pw;
    if (jy1 > dst->ph) jy1 = dst->ph;
    if (jx0 >= jx1 || jy0 >= jy1) return false;
    int span = jx1 - jx0;
    if (span > MAXSPAN) span = MAXSPAN;
    r->x0 = (Sint16)jx0; r->y0 = (Sint16)jy0; r->x1 = (Sint16)(jx0 + span); r->y1 = (Sint16)jy1;
    return true;
}

// A screen blit during a deferred frame. Returns false when it must be drawn
// now instead (what was deferred has then been drawn).
static bool defer_record(SDL_Surface *src, int sx, int sy, int w, int h, int dx, int dy,
                         int cx0, int cy0, int cx1, int cy1)
{
    if (s_ndefer >= MAXDEFER || src == g_screen) { FLUSH_WHY(src == g_screen ? "read screen" : "full"); defer_flush(); return false; }
    DeferOp &o = s_defer[s_ndefer];
    if (!blit_rect(dx, dy, w, h, cx0, cy0, cx1, cy1, &o.r)) return true; // nothing to draw
    const void *k = srckey(src);
    if (s_lastpend >= s_npend || s_pend[s_lastpend] != k) {
        int j = 0;
        while (j < s_npend && s_pend[j] != k) j++;
        if (j == s_npend) {
            if (s_npend >= MAXPEND) { FLUSH_WHY("images"); defer_flush(); return false; }
            s_pend[s_npend++] = k;
        }
        s_lastpend = j;
    }
    int j;
    o.src = src; o.skey = k; o.key = src->key;
    o.sx = (Sint16)sx; o.sy = (Sint16)sy; o.w = (Sint16)w; o.h = (Sint16)h; o.dx = (Sint16)dx; o.dy = (Sint16)dy;
    o.cx0 = (Sint16)cx0; o.cy0 = (Sint16)cy0; o.cx1 = (Sint16)cx1; o.cy1 = (Sint16)cy1;
    o.alpha = src->alpha; o.keyed = (Uint8)(src->colorkeyed != 0);
    o.match = -1;
    // kept only when it doesn't read the screen and its image can be watched
    o.sticky = s_sticky_mark && src->alpha >= 250 && s_nsticky < MAXKEPT;
    if (o.sticky) {
        j = 0;
        while (j < s_nwatch && s_watch[j] != k) j++;
        if (j == s_nwatch) {
            if (s_nwatch < MAXWATCH) s_watch[s_nwatch++] = k;
            else o.sticky = 0;
        }
    }
    if (o.sticky) {
        s_nsticky++;
        // same blit kept in this buffer? (same order as last time: look a
        // few entries ahead of the previous match)
        KeptBlit *K = s_kept[s_render];
        int n = s_nkept[s_render];
        for (int i = s_kwalk; i < n && i < s_kwalk + 8; i++) {
            KeptBlit &e = K[i];
            if (e.src == src && e.skey == k && e.sx == o.sx && e.sy == o.sy && e.w == o.w && e.h == o.h &&
                e.dx == o.dx && e.dy == o.dy && e.keyed == o.keyed && (!o.keyed || e.key == o.key) &&
                e.r.x0 == o.r.x0 && e.r.y0 == o.r.y0 && e.r.x1 == o.r.x1 && e.r.y1 == o.r.y1 &&
                e.valid && !e.used) {
                e.used = 1;
                o.match = (Sint16)i;
                s_kwalk = i + 1;
                break;
            }
        }
    }
    s_ndefer++;
    return true;
}

// Draw what was deferred: clear the kept areas that are not reused, then draw
// everything not reused, in order.
static void defer_flush(void)
{
    if (!s_defer_on) return;
    s_defer_on = false;
    int b = s_render;
    KeptBlit *K = s_kept[b];
    int nk = s_nkept[b];
    int nd = s_ndefer;
    Uint16 g[12] = {0};
    int nc = 0;
    for (int k = 0; k < nk; k++)
        if (!K[k].valid || !K[k].used) { s_crect[nc++] = K[k].r; grid_add(g, K[k].r); }
    for (int i = 0; i < nd; i++)
        if (s_defer[i].match < 0) grid_add(g, s_defer[i].r);
    // a reused blit touching anything cleared or drawn is drawn again
    for (bool changed = true; changed; ) {
        changed = false;
        for (int i = 0; i < nd; i++) {
            DeferOp &o = s_defer[i];
            if (o.match < 0 || !grid_hit(g, o.r)) continue;
            bool hit = false;
            for (int c = 0; c < nc && !hit; c++) hit = rect_overlap(o.r, s_crect[c]);
            for (int j = 0; j < nd && !hit; j++) hit = s_defer[j].match < 0 && rect_overlap(o.r, s_defer[j].r);
            if (!hit) continue;
            o.match = -1;
            s_crect[nc++] = o.r;
            grid_add(g, o.r);
            changed = true;
        }
    }
#ifdef DS_HOST
    if (getenv("SMW_KEEPLOG")) {
        int ret = 0, st = 0;
        for (int i = 0; i < nd; i++) { if (s_defer[i].sticky) st++; if (s_defer[i].match >= 0) ret++; }
        int inv = 0;
        for (int k = 0; k < nk; k++) if (!K[k].valid) inv++;
        fprintf(stderr, "KEEP buf %d ops %d sticky %d kept %d reused %d invalid %d clear %d why %s\n", b, nd, st, nk, ret, inv, nc, s_flush_why);
    }
#endif
    Uint16 *fb = s_fb[b];
    for (int c = 0; c < nc; c++) fb_clear_rect(fb, s_crect[c].x0, s_crect[c].y0, s_crect[c].x1, s_crect[c].y1);
#ifdef DS_HOST
    {
        extern unsigned g_stat_px_clear;
        for (int c = 0; c < nc; c++) g_stat_px_clear += (s_crect[c].x1 - s_crect[c].x0) * (s_crect[c].y1 - s_crect[c].y0);
    }
#endif
    int nn = 0;
    s_replaying = true;
    for (int i = 0; i < nd; i++) {
        DeferOp &o = s_defer[i];
        if (o.match < 0) {
            SDL_Surface *src = o.src;
            Uint8 alpha = src->alpha;
            int keyed = src->colorkeyed;
            Uint32 key = src->key;
            src->alpha = o.alpha; src->colorkeyed = o.keyed; src->key = o.key;
            s_sticky_drawing = o.sticky;
            mapped_blit(src, o.sx, o.sy, o.w, o.h, g_screen, o.dx, o.dy, o.w, o.h, o.cx0, o.cy0, o.cx1, o.cy1);
            s_sticky_drawing = false;
            src->alpha = alpha; src->colorkeyed = keyed; src->key = key;
        }
        if (o.sticky) {
            KeptBlit &e = K[nn++];
            e.src = o.src; e.skey = o.skey; e.key = o.key;
            e.sx = o.sx; e.sy = o.sy; e.w = o.w; e.h = o.h; e.dx = o.dx; e.dy = o.dy;
            e.r = o.r; e.keyed = o.keyed; e.valid = 1; e.used = 0;
        }
    }
    s_replaying = false;
    s_nkept[b] = nn;
    s_ndefer = 0;
    s_npend = 0;
    watch_rebuild();
}

// a blit about to read src and write dst
static void watch_blit(SDL_Surface *src, SDL_Surface *dst)
{
    if (s_replaying) return;
    if (s_defer_on && (dst == g_screen || src == g_screen)) { FLUSH_WHY("other screen blit"); defer_flush(); }
    if (dst != g_screen) watch_write_slow(dst, false);
}

// s is about to be written or freed
static void watch_write_slow(const SDL_Surface *s, bool freeing)
{
    if (s_replaying) return;
    if (s == g_screen) {
        if (s_defer_on) { FLUSH_WHY(freeing ? "free screen" : "fill screen"); defer_flush(); }
        return;
    }
    const void *k = srckey(s);
    if (s_defer_on) {
        bool hit = s_cur_bg && srckey(s_cur_bg) == k; // read by deferred blends
        for (int i = 0; i < s_npend && !hit; i++) hit = s_pend[i] == k;
        if (hit) { FLUSH_WHY(freeing ? "free image" : "write image"); defer_flush(); }
    }
    // changed or freed (its address may be reused): the kept blits are no
    // longer trusted; their areas are cleared and drawn again (invalid
    // entries never match)
    for (int i = 0; i < s_nwatch; i++)
        if (s_watch[i] == k) {
#ifdef DS_HOST
            if (getenv("SMW_KEEPLOG")) fprintf(stderr, "KEEP invalidate (%s) %dx%d\n", freeing ? "free" : "write", s->w, s->h);
#endif
            kept_invalidate(k);
            return;
        }
    (void)freeing;
}

extern "C" void DS_StickyBegin(void) { s_sticky_mark = true; }
extern "C" void DS_StickyEnd(void)
{
    s_sticky_mark = false;
#ifdef DS_HOST
    if (getenv("SMW_KEEPLOG")) fprintf(stderr, "KEEPEND defer %d sticky %d on %d\n", s_ndefer, s_nsticky, (int)s_defer_on);
#endif
}

extern "C" int SDL_UpperBlit(SDL_Surface *src, SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect)
{
    if (!src || !dst) { SDL_SetError("blit: null surface"); return -1; }
    if (s_nodraw && dst == g_screen) return 0;

    int sx, sy, w, h;
    if (srcrect) { sx = srcrect->x; sy = srcrect->y; w = srcrect->w; h = srcrect->h; }
    else { sx = 0; sy = 0; w = src->w; h = src->h; }
    int dx = dstrect ? dstrect->x : 0, dy = dstrect ? dstrect->y : 0;

    // clip to source surface (as SDL_UpperBlit does)
    if (sx < 0) { w += sx; dx -= sx; sx = 0; }
    if (sy < 0) { h += sy; dy -= sy; sy = 0; }
    if (sx + w > src->w) w = src->w - sx;
    if (sy + h > src->h) h = src->h - sy;

    // clip to destination clip rect
    int cx0 = dst->clip_rect.x, cy0 = dst->clip_rect.y;
    int cx1 = cx0 + dst->clip_rect.w, cy1 = cy0 + dst->clip_rect.h;
    int ox = 0, oy = 0;
    if (dx < cx0) { ox = cx0 - dx; }
    if (dy < cy0) { oy = cy0 - dy; }
    int fw = w - ox, fh = h - oy;
    if (dx + w > cx1) fw = cx1 - dx - ox;
    if (dy + h > cy1) fh = cy1 - dy - oy;

    if (fw <= 0 || fh <= 0) {
        if (dstrect) { dstrect->w = 0; dstrect->h = 0; }
        return 0;
    }

    if (!(s_defer_on && dst == g_screen && defer_record(src, sx + ox, sy + oy, fw, fh, dx + ox, dy + oy, cx0, cy0, cx1, cy1)))
        mapped_blit(src, sx + ox, sy + oy, fw, fh, dst, dx + ox, dy + oy, fw, fh, cx0, cy0, cx1, cy1);

    if (dstrect) {
        dstrect->x = (Sint16)(dx + ox); dstrect->y = (Sint16)(dy + oy);
        dstrect->w = (Uint16)fw; dstrect->h = (Uint16)fh;
    }
    return 0;
}

extern "C" int SDL_SoftStretch(SDL_Surface *src, SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect)
{
    if (!src || !dst) return -1;
    if (s_nodraw && dst == g_screen) return 0;
    int sx = 0, sy = 0, sw = src->w, sh = src->h;
    if (srcrect) { sx = srcrect->x; sy = srcrect->y; sw = srcrect->w; sh = srcrect->h; }
    int dx = 0, dy = 0, dw = dst->w, dh = dst->h;
    if (dstrect) { dx = dstrect->x; dy = dstrect->y; dw = dstrect->w; dh = dstrect->h; }
    bool keyed = src->colorkeyed;
    src->colorkeyed = 0; // SDL_SoftStretch ignores colour keys
    mapped_blit(src, sx, sy, sw, sh, dst, dx, dy, dw, dh, 0, 0, dst->w, dst->h);
    src->colorkeyed = keyed;
    return 0;
}

extern "C" int SDL_FillRect(SDL_Surface *dst, SDL_Rect *r, Uint32 color)
{
    if (!dst) return -1;
    if (s_nodraw && dst == g_screen) return 0;
    watch_write(dst);
    mbg_note_write(dst->pixels);
    shade_note_write(dst->pixels);
    static_note_write(dst->pixels);
    spans_note_write(dst);
    if (dst->kind == DSK_S8) promote_to_s16(dst);
    int x0 = 0, y0 = 0, x1 = dst->w, y1 = dst->h;
    if (r) {
        x0 = r->x; y0 = r->y; x1 = r->x + r->w; y1 = r->y + r->h;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > dst->w) x1 = dst->w;
        if (y1 > dst->h) y1 = dst->h;
    }
    if (x0 >= x1 || y0 >= y1) return 0;
    int jx0 = dst_pix(x0, dst->xnum, dst->xden), jx1 = dst_pix(x1, dst->xnum, dst->xden);
    int jy0 = dst_pix(y0, dst->ynum, dst->yden), jy1 = dst_pix(y1, dst->ynum, dst->yden);
    if (!r) { jx0 = 0; jy0 = 0; jx1 = dst->pw; jy1 = dst->ph; }
    if (jx0 < 0) jx0 = 0;
    if (jy0 < 0) jy0 = 0;
    if (jx1 > dst->pw) jx1 = dst->pw;
    if (jy1 > dst->ph) jy1 = dst->ph;
    if (is_screen(dst)) {
        if (s_frame_mode == 0) screen_touch(jx0 == 0 && jy0 == 0 && jx1 == dst->pw && jy1 == dst->ph);
        mark_dirty(jx0, jy0, jx1, jy1);
    }
    if (dst->kind == DSK_S16) {
        Uint16 c = (Uint16)color | 0x8000;
        Uint32 c2 = c | ((Uint32)c << 16);
        for (int y = jy0; y < jy1; y++) {
            Uint16 *row = (Uint16 *)((Uint8 *)dst->pixels + y * dst->pitch);
            int x = jx0;
            if ((x & 1) && x < jx1) row[x++] = c;
            Uint32 *w32 = (Uint32 *)(row + x);
            int n = (jx1 - x) >> 1;
            for (int i = 0; i < n; i++) w32[i] = c2;
            x += n * 2;
            if (x < jx1) row[x] = c;
        }
    } else {
        for (int y = jy0; y < jy1; y++) {
            Uint8 *row = (Uint8 *)dst->pixels + y * dst->pitch;
            for (int x = jx0; x < jx1; x++) {
                row[x * 3] = color & 0xff; row[x * 3 + 1] = (color >> 8) & 0xff; row[x * 3 + 2] = (color >> 16) & 0xff;
            }
        }
    }
    return 0;
}

extern "C" int SDL_SaveBMP(SDL_Surface *, const char *) { return -1; }
extern "C" void SDL_WM_SetCaption(const char *, const char *) {}
extern "C" int SDL_ShowCursor(int) { return 0; }

// ---------------------------------------------------------------------------
// screen
// ---------------------------------------------------------------------------
extern "C" SDL_Surface *DS_GetScreen(void) { return g_screen; }

extern "C" SDL_Surface *SDL_SetVideoMode(int width, int height, int, Uint32)
{
    if (g_screen) return g_screen;
    // two 256x192 RGB555 overlay buffers in VRAM (see "Screen composition")
    g_screen = surf_alloc(DSK_S16, width, height, 256, 192, 2, 5, 2, 5, false);
    g_screen->pitch = 512;
    g_screen->refcount = 1 << 30;
    DS_VideoInit();                 // calls DS_ScreenSetBuffers
    g_screen->pixels = s_fb[s_render];
    return g_screen;
}

extern "C" int SDL_Flip(SDL_Surface *s)
{
    DS_Present(s);
    return 0;
}
