/* newlib's (third_party/newlib), with its getopt.c (mk/sim.mk): getopt
   that takes options after the operands too, as LeptOS's does (MinGW's
   stops at the first operand). Its prototypes name their parameters
   __argc and __argv, which MinGW's stdlib.h makes macros: not here. */
#pragma push_macro("__argc")
#pragma push_macro("__argv")
#undef __argc
#undef __argv
#include "../../../../third_party/newlib/newlib/libc/include/getopt.h"
#pragma pop_macro("__argv")
#pragma pop_macro("__argc")
