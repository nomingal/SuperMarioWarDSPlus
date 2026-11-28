// DS port internal helpers
#ifndef DS_PORT_H
#define DS_PORT_H
#include "SDL.h"
#ifdef __cplusplus
extern "C" {
#endif
SDL_Surface *DS_GetScreen(void);
void DS_VideoInit(void);
void DS_Present(SDL_Surface *screen);
void DS_ReportOOM(int bytes);
SDL_Surface *DS_CreateScaled(int kind, int w, int h, int num, int den);
SDL_Surface *DS_ScaleSurfaceTo(SDL_Surface *src, int num, int den);
SDL_Surface *DS_Compact(SDL_Surface *s);
void DS_SetNextPaletteSize(int n);
void DS_SetNextSurfaceScale(int num, int den);
void *DS_VRAMSlot(int slot);
void DS_SetStage(const char *what);
void DS_ScreenSetBuffers(void *a, void *b);
void DS_ScreenSetSingleBuffer(bool on);
void *DS_WorldBackBuffer(void);          // 96 KB at the end of bank C (world map)
void DS_SetNoDraw(bool on);
void DS_SetFrameSkip(bool allowed); // platform: allow dropping late frames (games only)
void DS_ShowBuffer(void *fb); // platform: display fb now, background layer off
bool DS_BeginBackgroundFrame(SDL_Surface *bg, int shakex, int shakey);
bool DS_DrawBackdrop(SDL_Surface *src);   // menus: backdrop on the hardware layer
bool DS_BlitStatic(SDL_Surface *src, SDL_Rect *srcrect, SDL_Rect *dstrect); // world map base
void DS_StickyBegin(void);                // game: the map blocks follow (kept between frames)
void DS_StickyEnd(void);
void DS_ExitToLoader(void);               // main menu Exit (does not return on the DS)
bool DS_ScreenEndFrame(void **shown, SDL_Surface **bg, int *bgx, int *bgy);
void DS_InitTilesetSlots(void);
void DS_InitPixelHeap(size_t keep);
int DS_PixelCompactions(void);
size_t DS_PixelHeapSize(void);
int DS_PixelFallbacks(void);
void DS_UseTilesetSlot(int on);
SDL_Surface *DS_CreateVRAMSurface(int slot);
SDL_Surface *DS_CreateVRAMSurfaceAt(void *addr, size_t maxbytes, int w, int h);
void *DS_WorldVRAM(int i, size_t *bytes);
void *DS_AnimPageVRAM(size_t *bytes);
bool DS_ImageInfo(const char *path, int *w, int *h);
void *DS_LoadFile(const char *path, size_t *size);
size_t DS_FreeMem(void);
void DS_Status(const char *fmt, ...);
int DS_LZDecode(const unsigned char *src, size_t srclen, unsigned char *dst, size_t dstlen);
int DS_LZDecodeFile(FILE *f, size_t srclen, unsigned char *dst, size_t dstlen);
extern int g_ds_frames;
#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
#include "gfx/SFont.h"
SFont_Font *DS_LoadFont(const char *path);
#endif
#endif
