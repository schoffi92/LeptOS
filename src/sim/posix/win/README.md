# src/sim/posix/win

POSIX headers for LeptOS's programs in the simulator's Windows build
(mk/sim.mk, SIM_HOST=windows), searched before MinGW's. They are built
with NO_OLDNAMES, so MinGW's headers keep to their own names (_open,
struct _stat...) and these give the POSIX ones: the types (64-bit off_t
and ino_t, uid_t...), struct stat, the O_ and S_ values (Linux's), and
the declarations of what LeptOS's POSIX layer (src/user/posix) defines.
Where LeptOS has a header of its own that needs nothing of newlib's
(poll.h, sys/termios.h, sys/utsname.h...), the one here includes it.
