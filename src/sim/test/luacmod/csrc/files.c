/*
 * files.c - require "sub.files" in make sim-check: a module that uses the C
 * library. Its files are the simulated machine's, not the PC's.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lua.h"
#include "lauxlib.h"

/* write(path, text): with stdio */
static int f_write(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    FILE *f = fopen(path, "w");
    if (!f)
        return luaL_fileresult(L, 0, path);
    fprintf(f, "%s:%d\n", luaL_checkstring(L, 2), 42);
    fputs("end\n", f);
    return luaL_fileresult(L, fclose(f) == 0, path);
}

/* read(path): with open and read */
static int f_read(lua_State *L)
{
    char buf[200];
    int fd = open(luaL_checkstring(L, 1), O_RDONLY);
    if (fd < 0)
        return luaL_fileresult(L, 0, lua_tostring(L, 1));
    ssize_t n = read(fd, buf, sizeof buf);
    close(fd);
    lua_pushlstring(L, buf, n < 0 ? 0 : (size_t)n);
    return 1;
}

/* info(path): size, owner; or nil and why */
static int f_info(lua_State *L)
{
    struct stat st;
    if (stat(luaL_checkstring(L, 1), &st) != 0)
        return luaL_fileresult(L, 0, lua_tostring(L, 1));
    lua_pushinteger(L, (lua_Integer)st.st_size);
    lua_pushinteger(L, (lua_Integer)st.st_uid);
    return 2;
}

/* has(folder, name): with opendir */
static int f_has(lua_State *L)
{
    DIR *d = opendir(luaL_checkstring(L, 1));
    int found = 0;
    for (struct dirent *e; d && (e = readdir(d));)
        found |= !strcmp(e->d_name, luaL_checkstring(L, 2));
    if (d)
        closedir(d);
    lua_pushboolean(L, found);
    return 1;
}

/* whoami(): the user and the folder it runs in */
static int f_whoami(lua_State *L)
{
    char cwd[200];
    lua_pushinteger(L, (lua_Integer)getuid());
    lua_pushstring(L, getcwd(cwd, sizeof cwd));
    return 2;
}

/* say(text): to stdout, the C library's variable, through a pointer */
static int f_say(lua_State *L)
{
    int (*put)(const char *, FILE *) = fputs;
    lua_pushboolean(L, put(luaL_checkstring(L, 1), stdout) >= 0 && fflush(stdout) == 0);
    return 1;
}

/* memory(n): malloc, snprintf, qsort: the PC's own library */
static int up(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static int f_memory(lua_State *L)
{
    int n = (int)luaL_checkinteger(L, 1);
    int *v = malloc((size_t)n * sizeof *v);
    char text[64];
    for (int i = 0; i < n; i++)
        v[i] = (i * 7919) % n;
    qsort(v, (size_t)n, sizeof *v, up);
    snprintf(text, sizeof text, "%d %d %.2f", v[0], v[n - 1], 1.5);
    free(v);
    lua_pushstring(L, text);
    return 1;
}

int luaopen_sub_files(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        { "write", f_write }, { "read", f_read }, { "info", f_info }, { "has", f_has },
        { "whoami", f_whoami }, { "say", f_say }, { "memory", f_memory }, { NULL, NULL },
    };
    luaL_newlib(L, funcs);
    return 1;
}
