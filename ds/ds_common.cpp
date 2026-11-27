// Platform independent parts of the DS SDL layer (also used by the host test build)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "SDL.h"
#include "SDL_image.h"
#include "SDL_mixer.h"
#include "ds_port.h"

#ifdef DS_HOST
#define iprintf printf
#else
#include <nds.h>
#endif

extern "C" char *SDL_GetKeyName(SDLKey key)
{
    static char buf[16];
    switch (key) {
    case DSKEY_A: return (char *)"A";
    case DSKEY_B: return (char *)"B";
    case DSKEY_X: return (char *)"X";
    case DSKEY_Y: return (char *)"Y";
    case DSKEY_L: return (char *)"L";
    case DSKEY_R: return (char *)"R";
    case DSKEY_START: return (char *)"Start";
    case DSKEY_SELECT: return (char *)"Select";
    case DSKEY_UP: return (char *)"Up";
    case DSKEY_DOWN: return (char *)"Down";
    case DSKEY_LEFT: return (char *)"Left";
    case DSKEY_RIGHT: return (char *)"Right";
    case SDLK_UNKNOWN: return (char *)"None";
    default:
        snprintf(buf, sizeof(buf), "Key %d", (int)key);
        return buf;
    }
}

// ---------------------------------------------------------------------------
// files
// ---------------------------------------------------------------------------
extern "C" void *DS_LoadFile(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *p = malloc(len > 0 ? len : 1);
    if (!p) { fclose(f); DS_ReportOOM((int)len); return NULL; }
    if (fread(p, 1, len, f) != (size_t)len) { free(p); fclose(f); return NULL; }
    fclose(f);
    if (size) *size = (size_t)len;
    return p;
}

// LZ77 decoder reading the compressed stream from a file through a small buffer
struct LZReader {
    FILE *f;
    size_t left;
    unsigned char buf[1024];
    size_t pos, len;
    int get() {
        if (pos >= len) {
            if (left == 0) return -1;
            size_t n = left < sizeof(buf) ? left : sizeof(buf);
            len = fread(buf, 1, n, f);
            if (len == 0) return -1;
            left -= len;
            pos = 0;
            DS_AudioPump(); // keep the music going while loading
        }
        return buf[pos++];
    }
};

extern "C" int DS_LZDecodeFile(FILE *f, size_t srclen, unsigned char *dst, size_t dstlen)
{
    static LZReader r;
    r.f = f; r.left = srclen; r.pos = r.len = 0;
    int h0 = r.get(), h1 = r.get(), h2 = r.get(), h3 = r.get();
    if (h3 < 0 || h0 != 0x10) return -1;
    size_t outlen = (size_t)h1 | ((size_t)h2 << 8) | ((size_t)h3 << 16);
    if (outlen > dstlen) return -1;
    size_t di = 0;
    while (di < outlen) {
        int flags = r.get();
        if (flags < 0) return -1;
        for (int b = 0; b < 8 && di < outlen; b++, flags <<= 1) {
            if (flags & 0x80) {
                int a = r.get(), c = r.get();
                if (c < 0) return -1;
                unsigned v = ((unsigned)a << 8) | (unsigned)c;
                unsigned len = (v >> 12) + 3;
                unsigned disp = (v & 0xfff) + 1;
                if (disp > di) return -1;
                for (unsigned k = 0; k < len && di < outlen; k++, di++) dst[di] = dst[di - disp];
            } else {
                int c = r.get();
                if (c < 0) return -1;
                dst[di++] = (unsigned char)c;
            }
        }
    }
    return 0;
}

// LZ77 (GBA BIOS "LZ10") decoder
extern "C" int DS_LZDecode(const unsigned char *src, size_t srclen, unsigned char *dst, size_t dstlen)
{
    if (srclen < 4 || src[0] != 0x10) return -1;
    size_t outlen = src[1] | (src[2] << 8) | (src[3] << 16);
    if (outlen > dstlen) return -1;
    size_t si = 4, di = 0;
    while (di < outlen && si < srclen) {
        unsigned flags = src[si++];
        for (int b = 0; b < 8 && di < outlen; b++, flags <<= 1) {
            if (flags & 0x80) {
                if (si + 1 >= srclen) return -1;
                unsigned v = (src[si] << 8) | src[si + 1];
                si += 2;
                unsigned len = (v >> 12) + 3;
                unsigned disp = (v & 0xfff) + 1;
                if (disp > di) return -1;
                for (unsigned k = 0; k < len && di < outlen; k++, di++) dst[di] = dst[di - disp];
            } else {
                if (si >= srclen) return -1;
                dst[di++] = src[si++];
            }
        }
    }
    return di == outlen ? 0 : -1;
}

// ---------------------------------------------------------------------------
// images (converted ".dsi" data stored under the original file names)
// ---------------------------------------------------------------------------
struct DSIHeader {
    char magic[4];
    Uint8 kind, reserved;
    Uint16 palcount;
    Uint16 w, h, pw, ph;
    Uint8 xnum, xden, ynum, yden;
    Uint32 rawsize, compsize;
};

// Pixel font: DSI image followed by "CPOS" + count + maxpos + positions
SFont_Font *DS_LoadFont(const char *path)
{
    SDL_Surface *s = IMG_Load(path);
    if (!s) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) { SDL_FreeSurface(s); return NULL; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    SFont_Font *font = NULL;
    // the position table is the last part of the file
    for (long off = len - 8; off >= 28; off--) {
        char tag[4];
        fseek(f, off, SEEK_SET);
        if (fread(tag, 1, 4, f) != 4) break;
        if (memcmp(tag, "CPOS", 4)) continue;
        Uint16 n, maxpos;
        if (fread(&n, 2, 1, f) != 1 || fread(&maxpos, 2, 1, f) != 1) break;
        if (n > 512 || off + 8 + (long)n * 4 != len) continue;
        font = (SFont_Font *)calloc(1, sizeof(SFont_Font));
        if (!font) break;
        for (int i = 0; i < n; i++) {
            Sint32 v;
            if (fread(&v, 4, 1, f) != 1) { free(font); font = NULL; break; }
            font->CharPos[i] = v;
        }
        if (font) font->MaxPos = maxpos;
        break;
    }
    fclose(f);
    if (!font) {
        SDL_SetError("%s: no glyph table", path);
        SDL_FreeSurface(s);
        return NULL;
    }
    font->Surface = s;
    SDL_SetColorKey(s, SDL_SRCCOLORKEY, 0xFC1F); // palette index 0
    return font;
}

extern "C" bool DS_ImageInfo(const char *path, int *w, int *h)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    DSIHeader hd;
    bool ok = fread(&hd, sizeof(hd), 1, f) == 1 && !memcmp(hd.magic, "DSI1", 4);
    fclose(f);
    if (ok) { *w = hd.w; *h = hd.h; }
    return ok;
}

extern "C" SDL_Surface *IMG_Load(const char *file)
{
    DS_SetStage(file);
    FILE *f = fopen(file, "rb");
    if (!f) { SDL_SetError("can't open %s", file); return NULL; }
    DSIHeader hd;
    if (fread(&hd, sizeof(hd), 1, f) != 1 || memcmp(hd.magic, "DSI1", 4)) {
        fclose(f);
        SDL_SetError("%s: not a DSI image", file);
        return NULL;
    }
    SDL_Surface *s;
    if (hd.kind == DSK_RGB24)
        s = SDL_CreateRGBSurface(SDL_DSFULLRES, hd.w, hd.h, 24, 0, 0, 0, 0);
    else {
        if (hd.kind == DSK_S8) DS_SetNextPaletteSize(hd.palcount);
        s = DS_CreateScaled(hd.kind, hd.w, hd.h, hd.xnum, hd.xden);
        if (s) { s->ynum = hd.ynum; s->yden = hd.yden; }
    }
    if (!s) { fclose(f); return NULL; }
    if (s->pw != hd.pw || s->ph != hd.ph || (Uint32)s->pitch * s->ph != hd.rawsize) {
        iprintf("DSI size mismatch %s\n", file);
        SDL_FreeSurface(s);
        fclose(f);
        return NULL;
    }
    if (hd.kind == DSK_S8) {
        if (hd.palcount > s->npal || fread(s->pal, 2, hd.palcount, f) != hd.palcount) goto fail;
        for (int i = 0; i < hd.palcount; i++) s->pal[i] |= 0x8000; // opaque bit
    }
    if (hd.compsize == 0) {
        // in 16 KB pieces, keeping the music fed in between
        for (Uint32 done = 0; done < hd.rawsize;) {
            Uint32 n = hd.rawsize - done < 16384 ? hd.rawsize - done : 16384;
            if (fread((Uint8 *)s->pixels + done, 1, n, f) != n) goto fail;
            done += n;
            DS_AudioPump();
        }
    } else {
        // decode straight from the file (no temporary buffer of the whole
        // compressed data: big transient blocks fragment the DS heap)
        if (DS_LZDecodeFile(f, hd.compsize, (unsigned char *)s->pixels, hd.rawsize)) goto fail;
    }
    fclose(f);
#ifdef DS_HOST
    if (getenv("SMW_MEMLOG")) printf("MEM img %7d %s\n", (int)(s->pitch * s->ph + (s->pal ? 512 : 0)), file);
#endif
    return s;
fail:
    fclose(f);
    SDL_FreeSurface(s);
    SDL_SetError("%s: read error", file);
    return NULL;
}

