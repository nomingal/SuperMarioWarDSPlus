#ifndef DS_SDL_IMAGE_H
#define DS_SDL_IMAGE_H
#include "SDL.h"
#ifdef __cplusplus
extern "C" {
#endif
#define IMG_INIT_PNG 2
#define SDL_IMAGE_VERSION(x) SDL_VERSION(x)
int IMG_Init(int flags);
void IMG_Quit(void);
SDL_Surface *IMG_Load(const char *file);
const SDL_version *IMG_Linked_Version(void);
#define IMG_GetError SDL_GetError
#define IMG_SetError SDL_SetError
#ifdef __cplusplus
}
#endif
#endif
