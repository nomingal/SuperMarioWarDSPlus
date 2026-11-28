#include "gfxFont.h"

#include "SDL_image.h"
#include "sdl12wrapper.h"
#ifdef __NDS__
#include "ds_port.h"
#include "SFont.h"
#endif

#include <cstdio>
#include <cstdarg>
#include <cassert>
#ifdef __NDS__
#include "ds_iostream.h"
#else
#include <iostream>
#endif

using namespace std;

extern SDL_Surface * blitdest;

gfxFont::gfxFont()
{
    m_font = NULL;
}

gfxFont::~gfxFont()
{
    if (m_font)
        SFont_FreeFont(m_font);
};

bool gfxFont::init(const std::string& filename)
{
    if (m_font)
        SFont_FreeFont(m_font);

    cout << "loading font " << filename << " ... ";

#ifdef __NDS__
    // DS: fonts are converted to pixel fonts drawn 1:1 on the screen pixels;
    // the glyph positions are stored after the image (made by the data converter)
    m_font = DS_LoadFont(filename.c_str());
    if (!m_font) {
        cout << endl << " ERROR: Couldn't load font " << filename << ": " << SDL_GetError() << endl;
        return false;
    }
    cout << "done" << endl;
    return true;
#endif

    SDL_Surface *fontsurf = IMG_Load(filename.c_str());
    if (fontsurf == NULL) {
        cout << endl << " ERROR: Couldn't load file "
             << filename << ": " << SDL_GetError() << endl;
        return false;
    }

    m_font = SFont_InitFont(fontsurf);
    if (!m_font) {
        cout << endl << " ERROR: an error occurre while loading the font." << endl;
        return false;
    }

    cout << "done" << endl;
    return true;
}

void gfxFont::draw(int x, int y, const std::string& s)
{
    //if (y + getHeight() < 0)
    //	return;

    SFont_Write(blitdest, m_font, x, y, s.c_str());
}

void gfxFont::drawChopRight(int x, int y, int width, const char *s)
{
    //if (y + getHeight() < 0)
    //	return;

    SFont_WriteChopRight(blitdest, m_font, x, y, width, s);
}

void gfxFont::drawChopLeft(int x, int y, int width, const char *s)
{
    //if (y + getHeight() < 0)
    //	return;

    SFont_WriteChopLeft(blitdest, m_font, x, y, width, s);
}

void gfxFont::drawCentered(int x, int y, const char *text)
{
    //if (y + getHeight() < 0)
    //	return;

    SFont_WriteCenter(blitdest, m_font, x, y, text);
};

void gfxFont::drawChopCentered(int x, int y, int width, const char *text)
{
    //if (y + getHeight() < 0)
    //	return;

    SFont_WriteChopCenter(blitdest, m_font, x, y, width, text);
};

void gfxFont::drawRightJustified(int x, int y, const char *s, ...)
{
    char buffer[256];

    va_list zeiger;
    va_start(zeiger, s);
    vsprintf(buffer, s, zeiger);
    va_end(zeiger);

    //if (y + getHeight() < 0)
    //	return;

    SFont_WriteRight(blitdest, m_font, x, y, buffer);
};


void gfxFont::drawf(int x, int y, const char *s, ...)
{
    char buffer[256];

    va_list zeiger;
    va_start(zeiger, s);
    vsprintf(buffer, s, zeiger);
    va_end(zeiger);

    draw(x,y,buffer);
}

void gfxFont::setalpha(Uint8 alpha)
{
    if ( (SDL_SETALPHABYTE(m_font->Surface, SDL_TRUE, alpha)) < 0) {
        printf("\n ERROR: couldn't set alpha on sprite: %s\n", SDL_GetError());
    }
}
