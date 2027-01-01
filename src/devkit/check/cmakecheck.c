/* cmakecheck.c - the devkit check's CMake project (CMakeLists.txt). */
#include <stdio.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <SDL.h>

int main(void)
{
    FT_Library ft;
    if (FT_Init_FreeType(&ft) != 0 || SDL_Init(0) != 0)
        return 1;
    printf("FreeType and SDL %d.%d\n", SDL_MAJOR_VERSION, SDL_MINOR_VERSION);
    FT_Done_FreeType(ft);
    SDL_Quit();
    return 0;
}
