// Minimal SDL 1.2 compatible layer for the Nintendo DS port of Super Mario War.
// Surfaces keep the game's logical (640x480 space) dimensions in w/h, while
// the pixel data of most surfaces is stored pre-scaled (see ds_video.cpp).
#ifndef DS_SDL_H
#define DS_SDL_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t  Uint8;
typedef int8_t   Sint8;
typedef uint16_t Uint16;
typedef int16_t  Sint16;
typedef uint32_t Uint32;
typedef int32_t  Sint32;
typedef uint64_t Uint64;
typedef int64_t  Sint64;

typedef enum { SDL_FALSE = 0, SDL_TRUE = 1 } SDL_bool;

#define SDL_LIL_ENDIAN 1234
#define SDL_BIG_ENDIAN 4321
#define SDL_BYTEORDER SDL_LIL_ENDIAN

typedef struct SDL_Rect {
    Sint16 x, y;
    Uint16 w, h;
} SDL_Rect;

typedef struct SDL_Color { Uint8 r, g, b, unused; } SDL_Color;

typedef struct SDL_PixelFormat {
    void *palette;
    Uint8 BitsPerPixel;
    Uint8 BytesPerPixel;
    Uint8 Rloss, Gloss, Bloss, Aloss;
    Uint8 Rshift, Gshift, Bshift, Ashift;
    Uint32 Rmask, Gmask, Bmask, Amask;
    Uint32 colorkey;
    Uint8 alpha;
} SDL_PixelFormat;

// DS pixel storage kinds
#define DSK_RGB24 0   // full resolution, 3 bytes per pixel (R,G,B in memory)
#define DSK_S16   1   // scaled, RGB555 (DS native)
#define DSK_S8    2   // scaled, 8 bit indexed with a RGB555 palette

typedef struct DSPixBuf {
    int refcount;
    void *data;
    int pool;           // size in bytes (accounting)
    struct PHBlock *blk; // block in the compacting pixel heap (NULL: malloc)
    void *olddata;      // set while a compaction moves the buffer
    void *spans;        // opaque runs per row (keyed RGB555 images, see ds_video)
    int span_builds;    // how often they were built (rewritten images stop)
} DSPixBuf;

typedef struct SDL_Surface {
    Uint32 flags;
    SDL_PixelFormat *format;
    int w, h;            // logical size (game coordinates)
    Uint16 pitch;        // bytes per row of the physical buffer
    void *pixels;        // physical pixels
    SDL_Rect clip_rect;  // logical
    int refcount;

    // ---- DS specific ----
    int kind;
    int pw, ph;          // physical size
    int xnum, xden;      // physical = logical * num / den
    int ynum, yden;
    Uint16 *pal;         // DSK_S8 palette (npal entries)
    int npal;
    int colorkeyed;      // colour key active
    Uint32 key;          // key in the surface's own pixel representation
    Uint8 alpha;         // per surface alpha (255 = opaque)
    DSPixBuf *buf;       // shared pixel buffer (views share it)
    SDL_PixelFormat fmt; // storage for format
    struct SDL_Surface *reg_prev, *reg_next; // registry (pixel heap compaction)
} SDL_Surface;

#define SDL_SWSURFACE   0x00000000
#define SDL_HWSURFACE   0x00000001
#define SDL_HWACCEL     0x00000100
#define SDL_SRCCOLORKEY 0x00001000
#define SDL_RLEACCEL    0x00004000
#define SDL_SRCALPHA    0x00010000
#define SDL_FULLSCREEN  0x80000000
#define SDL_DSFULLRES   0x00200000   // DS: create a full resolution 24bpp surface

#define SDL_MUSTLOCK(s) 0
#define SDL_ALPHA_OPAQUE 255

// ---------------- video ----------------
SDL_Surface *SDL_CreateRGBSurface(Uint32 flags, int width, int height, int depth,
                                  Uint32 Rmask, Uint32 Gmask, Uint32 Bmask, Uint32 Amask);
void SDL_FreeSurface(SDL_Surface *surface);
int SDL_LockSurface(SDL_Surface *surface);
void SDL_UnlockSurface(SDL_Surface *surface);
int SDL_UpperBlit(SDL_Surface *src, SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect);
#define SDL_BlitSurface SDL_UpperBlit
int SDL_SoftStretch(SDL_Surface *src, SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect);
int SDL_FillRect(SDL_Surface *dst, SDL_Rect *dstrect, Uint32 color);
Uint32 SDL_MapRGB(const SDL_PixelFormat *fmt, Uint8 r, Uint8 g, Uint8 b);
Uint32 SDL_MapRGBA(const SDL_PixelFormat *fmt, Uint8 r, Uint8 g, Uint8 b, Uint8 a);
void SDL_GetRGB(Uint32 pixel, const SDL_PixelFormat *fmt, Uint8 *r, Uint8 *g, Uint8 *b);
int SDL_SetColorKey(SDL_Surface *surface, Uint32 flag, Uint32 key);
int SDL_SetAlpha(SDL_Surface *surface, Uint32 flag, Uint8 alpha);
SDL_Surface *SDL_DisplayFormat(SDL_Surface *surface);
SDL_Surface *SDL_DisplayFormatAlpha(SDL_Surface *surface);
SDL_Surface *SDL_ConvertSurface(SDL_Surface *src, SDL_PixelFormat *fmt, Uint32 flags);
SDL_Surface *SDL_SetVideoMode(int width, int height, int bpp, Uint32 flags);
int SDL_Flip(SDL_Surface *screen);
void SDL_WM_SetCaption(const char *title, const char *icon);
int SDL_ShowCursor(int toggle);
int SDL_SaveBMP(SDL_Surface *surface, const char *file);

// DS helpers
SDL_Surface *DS_ScaleSurface(SDL_Surface *src);        // full res -> scaled (frees nothing)
SDL_Surface *DS_CreateView(SDL_Surface *src, int logw, int logh); // shares pixels, different logical size
void DS_SetCellScale(SDL_Surface *src, int cell);      // hint for DS_ScaleSurface

// ---------------- events ----------------
typedef enum {
    SDLK_UNKNOWN = 0, SDLK_BACKSPACE = 8, SDLK_TAB = 9, SDLK_RETURN = 13, SDLK_ESCAPE = 27,
    SDLK_SPACE = 32, SDLK_QUOTEDBL = 34, SDLK_QUOTE = 39, SDLK_PLUS = 43, SDLK_COMMA = 44,
    SDLK_MINUS = 45, SDLK_PERIOD = 46, SDLK_SLASH = 47,
    SDLK_0 = 48, SDLK_1, SDLK_2, SDLK_3, SDLK_4, SDLK_5, SDLK_6, SDLK_7, SDLK_8, SDLK_9,
    SDLK_COLON = 58, SDLK_SEMICOLON = 59, SDLK_LESS = 60, SDLK_EQUALS = 61, SDLK_GREATER = 62,
    SDLK_QUESTION = 63, SDLK_LEFTBRACKET = 91, SDLK_RIGHTBRACKET = 93, SDLK_UNDERSCORE = 95,
    SDLK_BACKQUOTE = 96,
    SDLK_a = 97, SDLK_b, SDLK_c, SDLK_d, SDLK_e, SDLK_f, SDLK_g, SDLK_h, SDLK_i, SDLK_j, SDLK_k,
    SDLK_l, SDLK_m, SDLK_n, SDLK_o, SDLK_p, SDLK_q, SDLK_r, SDLK_s, SDLK_t, SDLK_u, SDLK_v,
    SDLK_w, SDLK_x, SDLK_y, SDLK_z,
    SDLK_DELETE = 127,
    SDLK_UP = 273, SDLK_DOWN = 274, SDLK_RIGHT = 275, SDLK_LEFT = 276, SDLK_INSERT = 277,
    SDLK_HOME = 278, SDLK_END = 279, SDLK_PAGEUP = 280, SDLK_PAGEDOWN = 281,
    SDLK_F1 = 282, SDLK_F2, SDLK_F3, SDLK_F4, SDLK_F5,
    SDLK_RSHIFT = 303, SDLK_LSHIFT = 304, SDLK_RCTRL = 305, SDLK_LCTRL = 306,
    SDLK_RALT = 307, SDLK_LALT = 308,
    // Nintendo DS buttons (unique codes so no debug hotkey can be triggered)
    DSKEY_A = 360, DSKEY_B, DSKEY_X, DSKEY_Y, DSKEY_L, DSKEY_R, DSKEY_START, DSKEY_SELECT,
    DSKEY_UP, DSKEY_DOWN, DSKEY_LEFT, DSKEY_RIGHT,
    SDLK_LAST = 400
} SDLKey;

typedef enum {
    KMOD_NONE = 0, KMOD_LSHIFT = 0x1, KMOD_RSHIFT = 0x2, KMOD_LCTRL = 0x40, KMOD_RCTRL = 0x80,
    KMOD_LALT = 0x100, KMOD_RALT = 0x200
} SDLMod;

typedef struct SDL_keysym { Uint8 scancode; SDLKey sym; SDLMod mod; Uint16 unicode; } SDL_keysym;

enum {
    SDL_NOEVENT = 0, SDL_ACTIVEEVENT, SDL_KEYDOWN, SDL_KEYUP, SDL_MOUSEMOTION, SDL_MOUSEBUTTONDOWN,
    SDL_MOUSEBUTTONUP, SDL_JOYAXISMOTION, SDL_JOYBALLMOTION, SDL_JOYHATMOTION, SDL_JOYBUTTONDOWN,
    SDL_JOYBUTTONUP, SDL_QUIT
};

typedef struct SDL_KeyboardEvent { Uint8 type, which, state; SDL_keysym keysym; } SDL_KeyboardEvent;
typedef struct SDL_MouseMotionEvent { Uint8 type, which, state; Uint16 x, y; Sint16 xrel, yrel; } SDL_MouseMotionEvent;
typedef struct SDL_MouseButtonEvent { Uint8 type, which, button, state; Uint16 x, y; } SDL_MouseButtonEvent;
typedef struct SDL_JoyAxisEvent { Uint8 type, which, axis; Sint16 value; } SDL_JoyAxisEvent;
typedef struct SDL_JoyHatEvent { Uint8 type, which, hat, value; } SDL_JoyHatEvent;
typedef struct SDL_JoyButtonEvent { Uint8 type, which, button, state; } SDL_JoyButtonEvent;

typedef union SDL_Event {
    Uint8 type;
    SDL_KeyboardEvent key;
    SDL_MouseMotionEvent motion;
    SDL_MouseButtonEvent button;
    SDL_JoyAxisEvent jaxis;
    SDL_JoyHatEvent jhat;
    SDL_JoyButtonEvent jbutton;
} SDL_Event;

#define SDL_PRESSED 1
#define SDL_RELEASED 0
#define SDL_BUTTON(X) (1 << ((X)-1))
#define SDL_HAT_CENTERED 0
#define SDL_HAT_UP 1
#define SDL_HAT_RIGHT 2
#define SDL_HAT_DOWN 4
#define SDL_HAT_LEFT 8
#define SDL_ENABLE 1
#define SDL_DISABLE 0
#define SDL_QUERY -1

int SDL_PollEvent(SDL_Event *event);
int SDL_WaitEvent(SDL_Event *event);
Uint8 *SDL_GetKeyState(int *numkeys);
char *SDL_GetKeyName(SDLKey key);
SDLMod SDL_GetModState(void);

typedef struct _SDL_Joystick SDL_Joystick;
int SDL_NumJoysticks(void);
SDL_Joystick *SDL_JoystickOpen(int index);
void SDL_JoystickClose(SDL_Joystick *j);
int SDL_JoystickEventState(int state);
const char *SDL_JoystickName(int index);

// ---------------- system ----------------
#define SDL_INIT_TIMER    0x01
#define SDL_INIT_AUDIO    0x10
#define SDL_INIT_VIDEO    0x20
#define SDL_INIT_JOYSTICK 0x200
int SDL_Init(Uint32 flags);
int SDL_InitSubSystem(Uint32 flags);
void SDL_QuitSubSystem(Uint32 flags);
void SDL_Quit(void);
Uint32 SDL_GetTicks(void);
void SDL_Delay(Uint32 ms);
const char *SDL_GetError(void);
void SDL_SetError(const char *fmt, ...);

typedef struct SDL_version { Uint8 major, minor, patch; } SDL_version;
#define SDL_VERSION(x) { (x)->major = 1; (x)->minor = 2; (x)->patch = 15; }
const SDL_version *SDL_Linked_Version(void);

typedef struct SDL_RWops SDL_RWops;

#ifdef __cplusplus
}
#endif

#endif
