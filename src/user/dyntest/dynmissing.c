/* dynmissing - linked against libdynmissing.so, which is not installed:
   the loader must refuse to start it (exit code 127). dyntest runs it. */

#include "rat.h"

int dynmissing_function(void);

int main(void)
{
    rat_printf("dyntest: FAIL dynmissing started without its library (%d)\n", dynmissing_function());
    return 0;
}
