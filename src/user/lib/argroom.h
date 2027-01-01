/*
 * argroom.h - how many words fit in one run of a command, for xargs and
 * find -exec ... {} +.
 */

#ifndef ARGROOM_H
#define ARGROOM_H

#include <string.h>
#include <unistd.h>
#include <rat/abi.h>

extern char **environ;

/* The bytes the words of a run may have: what the kernel takes
   (RAT_ARGS_MAX), less the environment, the command's own arguments and
   what the C library adds (open files, the folder, the program's path). */
static inline size_t arg_room(char **cmd, int ncmd)
{
    char cwd[1024];
    size_t used = 512 + (getcwd(cwd, sizeof cwd) ? strlen(cwd) : 0);
    for (char **e = environ; *e; e++)
        used += strlen(*e) + 1;
    for (int i = 0; i < ncmd; i++)
        used += strlen(cmd[i]) + 1;
    return used < RAT_ARGS_MAX ? RAT_ARGS_MAX - used : 0;
}

/* How many words may follow the command's own ncmd. */
static inline int arg_words(int ncmd)
{
    return ncmd < RAT_ARGC_MAX ? RAT_ARGC_MAX - ncmd : 1;   /* 1: the run says what is wrong */
}

#endif
