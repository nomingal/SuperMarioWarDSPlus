// Host stand-in for ds_audio.cpp: validates the converted sound files and
// tracks channel lifetimes (so the game's channel callbacks behave), no output.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "SDL.h"
#include "SDL_mixer.h"

struct Mix_Chunk { Uint32 ms; void *data; };
struct Mix_Music { Uint32 blocks; };

static void (*s_cb)(int) = NULL;
static void (*s_mcb)(void) = NULL;
static struct { Mix_Chunk *c; Uint32 end; bool on; } s_ch[16];
static bool s_mplaying = false;
static int s_played = 0;
static SDL_version s_ver = {1, 2, 12};

extern "C" const SDL_version *Mix_Linked_Version(void) { return &s_ver; }
extern "C" const char *Mix_GetError(void) { return SDL_GetError(); }
extern "C" int Mix_OpenAudio(int, Uint16, int, int) { return 0; }
extern "C" void Mix_CloseAudio(void) {}
extern "C" int Mix_AllocateChannels(int n) { return n; }
extern "C" int Mix_QuerySpec(int *, Uint16 *, int *) { return 1; }

extern "C" Mix_Chunk *Mix_LoadWAV(const char *file)
{
    FILE *f = fopen(file, "rb");
    if (!f) { SDL_SetError("can't open %s", file); return NULL; }
    char hd[16];
    if (fread(hd, 16, 1, f) != 1 || memcmp(hd, "DSA1", 4)) { fclose(f); SDL_SetError("bad dsa %s", file); return NULL; }
    Uint16 rate; Uint32 bytes, samples;
    memcpy(&rate, hd + 6, 2); memcpy(&bytes, hd + 8, 4); memcpy(&samples, hd + 12, 4);
    Mix_Chunk *c = (Mix_Chunk *)calloc(1, sizeof(Mix_Chunk));
    c->data = malloc(bytes); // same memory footprint as on the DS
    if (fread(c->data, 1, bytes, f) != bytes) { fclose(f); free(c->data); free(c); return NULL; }
    fclose(f);
    c->ms = (Uint32)((Uint64)samples * 1000 / rate);
    return c;
}

extern "C" void Mix_FreeChunk(Mix_Chunk *c) { if (c) { free(c->data); free(c); } }

extern "C" int Mix_PlayChannel(int ch, Mix_Chunk *c, int loops)
{
    if (!c) return -1;
    if (ch < 0) for (int i = 0; i < 16; i++) if (!s_ch[i].on) { ch = i; break; }
    if (ch < 0) return -1;
    s_ch[ch].c = c; s_ch[ch].on = true;
    s_ch[ch].end = loops < 0 ? 0xffffffffu : SDL_GetTicks() + c->ms * (loops + 1) + 20;
    s_played++;
    return ch;
}

static void fin(int i) { if (s_ch[i].on) { s_ch[i].on = false; if (s_cb) s_cb(i); } }
extern "C" int Mix_HaltChannel(int ch) { if (ch < 0) for (int i = 0; i < 16; i++) fin(i); else if (ch < 16) fin(ch); return 0; }
extern "C" void Mix_Pause(int) {}
extern "C" void Mix_Resume(int) {}
extern "C" int Mix_Playing(int ch) { return ch >= 0 && ch < 16 && s_ch[ch].on; }
extern "C" int Mix_Volume(int, int v) { return v; }
extern "C" void Mix_ChannelFinished(void (*cb)(int)) { s_cb = cb; }

extern "C" Mix_Music *Mix_LoadMUS(const char *file)
{
    FILE *f = fopen(file, "rb");
    if (!f) { SDL_SetError("can't open %s", file); return NULL; }
    char hd[16];
    bool ok = fread(hd, 16, 1, f) == 1 && !memcmp(hd, "DSM1", 4);
    fclose(f);
    if (!ok) { SDL_SetError("bad dsm %s", file); return NULL; }
    Mix_Music *m = (Mix_Music *)calloc(1, sizeof(Mix_Music));
    memcpy(&m->blocks, hd + 8, 4);
    return m;
}
extern "C" void Mix_FreeMusic(Mix_Music *m) { free(m); }
extern "C" int Mix_PlayMusic(Mix_Music *m, int) { s_mplaying = m != NULL; return m ? 0 : -1; }
extern "C" int Mix_HaltMusic(void) { s_mplaying = false; return 0; }
extern "C" void Mix_PauseMusic(void) {}
extern "C" void Mix_ResumeMusic(void) {}
extern "C" int Mix_PlayingMusic(void) { return s_mplaying; }
extern "C" int Mix_VolumeMusic(int v) { return v; }
extern "C" void Mix_HookMusicFinished(void (*cb)(void)) { s_mcb = cb; }

extern "C" void DS_AudioPump(void) {}
extern "C" void DS_AudioIdleFeed(void) {}

extern "C" void DS_AudioUpdate(void)
{
    Uint32 now = SDL_GetTicks();
    for (int i = 0; i < 16; i++)
        if (s_ch[i].on && s_ch[i].end != 0xffffffffu && (Sint32)(now - s_ch[i].end) >= 0) fin(i);
}
