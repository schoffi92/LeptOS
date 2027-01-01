/* The simulator builds LeptOS's POSIX layer against the host's headers;
   MinGW has no <ifaddrs.h>, so the layer's own is used everywhere. */
#include "../../../user/posix/include/ifaddrs.h"
