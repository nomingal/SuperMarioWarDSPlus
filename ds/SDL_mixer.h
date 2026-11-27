// SDL_mixer compatible API on top of maxmod (DS port)
#ifndef DS_SDL_MIXER_H
#define DS_SDL_MIXER_H
#include "SDL.h"
#ifdef __cplusplus
extern "C" {
#endif
#define DECLSPEC
#define AUDIO_S16 0x8010
#define MIX_MAX_VOLUME 128
#define SDL_MIXER_VERSION(x) SDL_VERSION(x)
typedef struct Mix_Chunk Mix_Chunk;
typedef struct Mix_Music Mix_Music;
int Mix_OpenAudio(int frequency, Uint16 format, int channels, int chunksize);
void Mix_CloseAudio(void);
int Mix_AllocateChannels(int numchans);
int Mix_QuerySpec(int *frequency, Uint16 *format, int *channels);
const SDL_version *Mix_Linked_Version(void);
Mix_Chunk *Mix_LoadWAV(const char *file);
void Mix_FreeChunk(Mix_Chunk *chunk);
int Mix_PlayChannel(int channel, Mix_Chunk *chunk, int loops);
int Mix_HaltChannel(int channel);
void Mix_Pause(int channel);
void Mix_Resume(int channel);
int Mix_Playing(int channel);
int Mix_Volume(int channel, int volume);
void Mix_ChannelFinished(void (*cb)(int channel));
Mix_Music *Mix_LoadMUS(const char *file);
void Mix_FreeMusic(Mix_Music *music);
int Mix_PlayMusic(Mix_Music *music, int loops);
int Mix_HaltMusic(void);
void Mix_PauseMusic(void);
void Mix_ResumeMusic(void);
int Mix_PlayingMusic(void);
int Mix_VolumeMusic(int volume);
void Mix_HookMusicFinished(void (*cb)(void));
const char *Mix_GetError(void);
// DS: called once per frame from the main loop
void DS_AudioUpdate(void);
void DS_AudioPump(void);   // file loaders: refill the music buffer
void DS_AudioIdleFeed(void); // end of frame, before the vblank wait
#ifdef __cplusplus
}
#endif
#endif
