/* tlibapp - an app that needs libtlib.so.1 from the tlib library pack
   (manifest "needs"), found in /lib like any system library. */
#include <stdio.h>

int tlib_version(void);

int main(void)
{
    printf("tlibapp: libtlib %d\n", tlib_version());
    return tlib_version() == 120 ? 0 : 1;
}
