#ifndef TILESETMANAGER_H
#define TILESETMANAGER_H

#include "FileList.h"
#include "gfx/gfxSprite.h"
#include "map.h"

#include "SDL.h"
#include <vector>

class CTileset
{
	public:
		CTileset(const char * szdir);
		~CTileset();

		bool ReadTileTypeFile(char * szFile);
    char * GetName() {
        return szName;
    }

		TileType GetTileType(short iTileCol, short iTileRow);
		void SetTileType(short iTileCol, short iTileRow, TileType type);
		TileType IncrementTileType(short iTileCol, short iTileRow);

		void Draw(SDL_Surface * dstSurface, short iTileSize, SDL_Rect * srcRect, SDL_Rect * dstRect);

    short GetHeight() {
        return iHeight;
    }
    short GetWidth() {
        return iWidth;
    }

		void SaveTileset();

    SDL_Surface * GetSurface(short iIndex) {
        if (iIndex < 0 || iIndex > 2) return NULL;
#ifdef __NDS__
        if (!sSurfaces[0]) Load();
#endif
        return sSurfaces[iIndex];
    }

#ifdef __NDS__
    // DS: tileset images are loaded on demand (only the large one; the medium
    // and small versions are views of it) and evicted when memory is needed
    void Load();
    void Unload();
    bool IsLoaded() { return sSurfaces[0] != NULL; }
    unsigned int iLastUse;
#endif

	private:
		char szName[256];
		SDL_Surface * sSurfaces[3];
		gfxSprite sSprites[3];

		short iTileTypeSize;
		char szTilesetPath[1024];

		short iWidth, iHeight;

		char szGfxPack[256];
		char szDir[256];

		TileType * tiletypes;
};


//it was kinda a bad idea to have skinlist and announcer list based on this, because both are accessed in different ways (skinlist like an vector and announcer list like a list). grrrr
class CTilesetManager : public SimpleDirectoryList
{
    public:
		CTilesetManager();
        virtual ~CTilesetManager();
		void Init(const char * szGfxPack);

		short GetIndexFromName(const char * szName);

		void Draw(SDL_Surface * dstSurface, short iTilesetID, short iTileSize, short iSrcTileCol, short iSrcTileRow, short iDstTileCol, short iDstTileRow);

		void SaveTilesets();

    CTileset * GetClassicTileset() {
        return tClassicTileset;
    }
    short GetClassicTilesetIndex() {
        return iClassicTilesetIndex;
    }

		CTileset * GetTileset(short iID);
#ifdef __NDS__
		void EvictTilesets(CTileset * keep, int iMaxOthers);
		void UnloadAll();
#endif
		SDL_Rect rRects[3][32][32];

    private:
        std::vector<CTileset*> tilesetlist;
		CTileset * tClassicTileset;
		short iClassicTilesetIndex;
};

#endif // TILESETMANAGER_H
