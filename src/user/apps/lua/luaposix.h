/*
 * Forced into every Lua source file (-include, mk/lua.mk): what Lua takes
 * from POSIX on LeptOS, without LUA_USE_POSIX (which would also want
 * _setjmp and flockfile, which newlib does not build here). Lua's sources
 * stay unmodified; these are the hooks luaconf.h leaves open.
 *
 *   io.popen     popen/pclose (posix/popen.c: /bin/sh -c through a pipe)
 *   os.execute   already system(); its result is read as a wait status:
 *                true, "exit", 0 / nil, "exit", n / nil, "signal", n
 */
#ifndef LEPTOS_LUAPOSIX_H
#define LEPTOS_LUAPOSIX_H

#include <stdio.h>
#include <sys/wait.h>

#define l_popen(L,c,m)          ((void)L, fflush(NULL), popen(c,m))
#define l_pclose(L,file)        ((void)L, pclose(file))
#define l_checkmodep(m)         ((m[0] == 'r' || m[0] == 'w') && m[1] == '\0')

#define l_inspectstat(stat,what)  \
   if (WIFEXITED(stat)) { stat = WEXITSTATUS(stat); } \
   else if (WIFSIGNALED(stat)) { stat = WTERMSIG(stat); what = "signal"; }

#endif
