/*
 * errtext.c - RAT_E* codes in words (see errtext.h).
 */
#include <rat/abi.h>
#include "errtext.h"

const char *rat_strerror(int64_t error)
{
    switch (error) {
    case 0:                 return "no error";
    case RAT_EINVAL:        return "invalid argument";
    case RAT_EFAULT:        return "bad address";
    case RAT_ENOPROC:       return "no such process";
    case RAT_EFULL:         return "the receiver's mailbox is full";
    case RAT_ENOENT:        return "no such file or directory";
    case RAT_EEXIST:        return "it exists already";
    case RAT_EPERM:         return "not permitted";
    case RAT_EIO:           return "input/output error";
    case RAT_ENOSPC:        return "no space left";
    case RAT_ETIMEOUT:      return "timed out";
    case RAT_EISDIR:        return "it is a directory";
    case RAT_ENOTDIR:       return "not a directory";
    case RAT_ENOTEMPTY:     return "the directory is not empty";
    case RAT_EBADF:         return "bad file handle";
    case RAT_EACCES:        return "permission denied";
    case RAT_EAGAIN:        return "not ready yet, try again";
    case RAT_ELOOP:         return "too many symbolic links";
    case RAT_ECONNREFUSED:  return "connection refused";
    case RAT_ECONNRESET:    return "connection broken off";
    case RAT_EADDRINUSE:    return "port in use";
    case RAT_EADDRNOTAVAIL: return "not an address of this computer";
    case RAT_ENAMETOOLONG:  return "name too long";
    case RAT_EXDEV:         return "on another filesystem";
    case RAT_EROFS:         return "read-only filesystem";
    case RAT_EMLINK:        return "too many links";
    case RAT_EBUSY:         return "in use";
    case RAT_EPIPE:         return "nobody reads the pipe";
    case RAT_EINTR:         return "interrupted";
    default:                return "unknown error";
    }
}
