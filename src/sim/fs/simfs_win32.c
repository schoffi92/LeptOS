/*
 * simfs_win32.c: simfs's file calls on NTFS (see simfs_win32.h).
 *
 * Paths come in as simfs makes them: the served folder (as nt_realpath
 * gave it, with '/') and a LeptOS path under it, in UTF-8. Each becomes a
 * \\?\ path in UTF-16: '/' separates, and in the LeptOS part the
 * characters Windows refuses in a name are kept as U+F000 plus them.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "simfs_win32.h"

/* The C runtime's descriptors (io.h's: LeptOS's lib has an io.h of its
   own, first on the include path). */
_CRTIMP int __cdecl _open_osfhandle(intptr_t h, int flags);
_CRTIMP intptr_t __cdecl _get_osfhandle(int fd);
_CRTIMP int __cdecl _close(int fd);
_CRTIMP int __cdecl _dup(int fd);

/* What a FileDispositionInfoEx and a FileRenameInfoEx take (Windows 10
   1709 and 1809); older MinGW headers lack them. */
#ifndef FILE_DISPOSITION_FLAG_DELETE
#define FILE_DISPOSITION_FLAG_DELETE 0x1
#define FILE_DISPOSITION_FLAG_POSIX_SEMANTICS 0x2
#define FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE 0x10
#endif
#ifndef FILE_RENAME_FLAG_REPLACE_IF_EXISTS
#define FILE_RENAME_FLAG_REPLACE_IF_EXISTS 0x1
#define FILE_RENAME_FLAG_POSIX_SEMANTICS 0x2
#endif
#define NT_DISPOSITION_EX 21            /* FileDispositionInfoEx */
#define NT_RENAME_EX      22            /* FileRenameInfoEx */

#define WPATH 32768                     /* a \\?\ path's limit, in UTF-16 units */
#define MODE_STREAM L":leptos.mode"
static const char LINK_MAGIC[] = "!<leptos-symlink>\n";
#define LINK_MAX 4096

static char served[4096];               /* the served folder, from nt_realpath */
static size_t served_len;

/* ---- errors ------------------------------------------------------------ */

static int fail(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH: case ERROR_BAD_PATHNAME:
        errno = ENOENT; break;
    case ERROR_ACCESS_DENIED: case ERROR_WRITE_PROTECT: case ERROR_PRIVILEGE_NOT_HELD:
        errno = EACCES; break;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS:
        errno = EEXIST; break;
    case ERROR_DIR_NOT_EMPTY:
        errno = ENOTEMPTY; break;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL:
        errno = ENOSPC; break;
    case ERROR_FILENAME_EXCED_RANGE:
        errno = ENAMETOOLONG; break;
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION:
        errno = EBUSY; break;
    case ERROR_NOT_SAME_DEVICE:
        errno = EXDEV; break;
    case ERROR_DIRECTORY:
        errno = ENOTDIR; break;
    case ERROR_INVALID_NAME: case ERROR_INVALID_PARAMETER:
        errno = EINVAL; break;
    default:
        errno = EIO;
    }
    return -1;
}

/* ---- paths ------------------------------------------------------------- */

static int refused_char(unsigned c)
{
    return c == '"' || c == '*' || c == ':' || c == '<' || c == '>' || c == '?' ||
           c == '\\' || c == '|';
}

/* UTF-8 `s` (n bytes) onto `out` from `at`; '/' becomes '\'. In a LeptOS
   part (`names`), a character Windows refuses becomes U+F000 plus it, and
   '\' is one of them; elsewhere '\' separates, as '/' does. */
static int add_utf8(const char *s, size_t n, int names, WCHAR *out, size_t *at)
{
    if (!n)
        return 0;
    int w = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)n, out + *at,
                                (int)(WPATH - 1 - *at));
    if (w <= 0) {
        errno = GetLastError() == ERROR_INSUFFICIENT_BUFFER ? ENAMETOOLONG : EINVAL;
        return -1;
    }
    for (size_t i = *at; i < *at + (size_t)w; i++) {
        if (out[i] == L'/')
            out[i] = L'\\';
        else if (names && refused_char(out[i]))
            out[i] = (WCHAR)(0xF000 | out[i]);
    }
    *at += (size_t)w;
    return 0;
}

/* The \\?\ path of `path`; `stream`, if any, appended (a data stream). */
static int wpath(const char *path, const wchar_t *stream, WCHAR *out)
{
    static WCHAR tmp[WPATH];
    size_t len = strlen(path), keep = len, at = 0;
    if (served_len && !strncmp(path, served, served_len) &&
        (path[served_len] == '\0' || path[served_len] == '/'))
        keep = served_len;
    if (add_utf8(path, keep, 0, tmp, &at) < 0 || add_utf8(path + keep, len - keep, 1, tmp, &at) < 0)
        return -1;
    tmp[at] = 0;

    const WCHAR *full = tmp;
    static WCHAR abs[WPATH];
    int is_abs = (at >= 3 && tmp[1] == L':' && tmp[2] == L'\\') ||
                 (at >= 2 && tmp[0] == L'\\' && tmp[1] == L'\\');
    if (!is_abs) {
        DWORD n = GetFullPathNameW(tmp, WPATH, abs, NULL);
        if (n == 0 || n >= WPATH)
            return fail(GetLastError());
        full = abs;
    }
    if (full[0] == L'\\' && full[1] == L'\\') {
        if (full[2] == L'?' || full[2] == L'.')
            wcscpy(out, full);                          /* already \\?\ */
        else
            swprintf(out, WPATH, L"\\\\?\\UNC\\%ls", full + 2);
    } else {
        swprintf(out, WPATH, L"\\\\?\\%ls", full);
    }
    if (stream && wcslen(out) + wcslen(stream) < WPATH)
        wcscat(out, stream);
    return 0;
}

/* A name from Windows, back in UTF-8 (U+F000 plus a refused character is
   that character). */
static int name_utf8(const WCHAR *w, char *out, size_t size)
{
    static WCHAR tmp[MAX_PATH + 1];
    size_t n = wcslen(w);
    if (n > MAX_PATH)
        return -1;
    for (size_t i = 0; i <= n; i++)
        tmp[i] = (w[i] & 0xFF00) == 0xF000 && refused_char(w[i] & 0xFF) ? (WCHAR)(w[i] & 0xFF) : w[i];
    return WideCharToMultiByte(CP_UTF8, 0, tmp, -1, out, (int)size, NULL, NULL) > 0 ? 0 : -1;
}

/* ---- modes ------------------------------------------------------------- */

/* A file's default: 0755 in a folder called bin. */
static unsigned default_mode(const char *path, int dir)
{
    if (dir)
        return 0755;
    const char *slash = strrchr(path, '/');
    if (slash && slash - path >= 4 && !strncmp(slash - 4, "/bin", 4))
        return 0755;
    return 0644;
}

static int read_mode(const char *path, unsigned *mode)
{
    static WCHAR w[WPATH];
    if (wpath(path, MODE_STREAM, w) < 0)
        return -1;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    char buf[16] = { 0 };
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(h);
    if (!ok || !got)
        return -1;
    *mode = (unsigned)strtoul(buf, NULL, 8) & 07777;
    return 0;
}

/* Writing a stream would touch the file's times: they are put back. */
static int write_mode(const char *path, unsigned mode)
{
    static WCHAR w[WPATH], ws[WPATH];
    if (wpath(path, NULL, w) < 0 || wpath(path, MODE_STREAM, ws) < 0)
        return -1;
    HANDLE f = CreateFileW(w, FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                           NULL);
    if (f == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    FILETIME c, a, m;
    BOOL have_times = GetFileTime(f, &c, &a, &m);
    HANDLE h = CreateFileW(ws, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, CREATE_ALWAYS, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        CloseHandle(f);
        return fail(e);
    }
    char buf[8];
    int n = snprintf(buf, sizeof buf, "%04o", mode & 07777);
    DWORD put = 0;
    BOOL ok = WriteFile(h, buf, (DWORD)n, &put, NULL);
    CloseHandle(h);
    if (have_times)
        SetFileTime(f, &c, &a, &m);
    CloseHandle(f);
    return ok ? 0 : fail(GetLastError());
}

/* The modes the root was built with: "<root>.modes" beside the owners
   file ("<root>.owners"), "mode /path" lines; each given to its file if
   it has none yet (a mode changed since stays). */
void nt_import_modes(const char *owners_file)
{
    char path[4400];
    size_t n = strlen(owners_file);
    if (n < 7 || strcmp(owners_file + n - 7, ".owners") || n + 1 > sizeof path)
        return;
    snprintf(path, sizeof path, "%.*s.modes", (int)(n - 7), owners_file);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[4200], file[8400];
    while (fgets(line, sizeof line, f)) {
        unsigned mode;
        int at = 0;
        line[strcspn(line, "\n")] = '\0';
        if (sscanf(line, "%o %n", &mode, &at) != 1 || at == 0 || line[at] != '/')
            continue;
        snprintf(file, sizeof file, "%s%s", served, line + at);
        unsigned have;
        if (read_mode(file, &have) < 0)
            write_mode(file, mode);
    }
    fclose(f);
}

/* ---- stat -------------------------------------------------------------- */

static time_t unix_time(FILETIME t)
{
    uint64_t v = ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime;
    return (time_t)((int64_t)(v - 116444736000000000ull) / 10000000);
}

/* A symbolic link's target, from its file (open for reading). */
static ssize_t link_target(HANDLE h, char *buf, size_t size)
{
    char data[sizeof LINK_MAGIC - 1 + LINK_MAX];
    DWORD got = 0;
    LARGE_INTEGER zero = { 0 };
    if (!SetFilePointerEx(h, zero, NULL, FILE_BEGIN) ||
        !ReadFile(h, data, sizeof data, &got, NULL) || got < sizeof LINK_MAGIC - 1 ||
        memcmp(data, LINK_MAGIC, sizeof LINK_MAGIC - 1))
        return -1;
    size_t n = got - (sizeof LINK_MAGIC - 1);
    if (buf) {
        if (n > size)
            n = size;
        memcpy(buf, data + sizeof LINK_MAGIC - 1, n);
    }
    return (ssize_t)n;
}

static void fill(const BY_HANDLE_FILE_INFORMATION *fi, struct nt_stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_ino = ((uint64_t)fi->nFileIndexHigh << 32) | fi->nFileIndexLow;
    st->st_nlink = fi->nNumberOfLinks;
    st->st_size = (int64_t)(((uint64_t)fi->nFileSizeHigh << 32) | fi->nFileSizeLow);
    st->st_atime = unix_time(fi->ftLastAccessTime);
    st->st_mtime = unix_time(fi->ftLastWriteTime);
    st->st_ctime = unix_time(fi->ftLastWriteTime);
}

static int stat_handle(HANDLE h, const char *path, struct nt_stat *st, int links)
{
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi))
        return fail(GetLastError());
    fill(&fi, st);
    int dir = (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (links && !dir && st->st_size >= (int64_t)(sizeof LINK_MAGIC - 1) &&
        st->st_size <= (int64_t)(sizeof LINK_MAGIC - 1 + LINK_MAX)) {
        ssize_t n = link_target(h, NULL, 0);
        if (n >= 0) {
            st->st_mode = S_IFLNK | 0777;
            st->st_size = n;
            return 0;
        }
    }
    unsigned mode;
    if (!path || read_mode(path, &mode) < 0)
        mode = default_mode(path ? path : "", dir);
    st->st_mode = (dir ? S_IFDIR : S_IFREG) | mode;
    return 0;
}

int nt_lstat(const char *path, struct nt_stat *st)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return -1;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE)      /* a file we may not read: its attributes */
        h = CreateFileW(w, FILE_READ_ATTRIBUTES,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    int r = stat_handle(h, path, st, 1);
    CloseHandle(h);
    return r;
}

/* ---- descriptors ------------------------------------------------------- */

#define MAX_FDS 4096
static char *fd_path[MAX_FDS];          /* for fstat's and fchmod's mode */

int nt_open(const char *path, int flags, ...)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return -1;
    DWORD access = (flags & (_O_RDWR | _O_WRONLY)) ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    DWORD how = (flags & _O_CREAT) ? ((flags & _O_EXCL) ? CREATE_NEW : OPEN_ALWAYS) : OPEN_EXISTING;
    HANDLE h = CreateFileW(w, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           how, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    int fd = _open_osfhandle((intptr_t)h, _O_BINARY | ((flags & (_O_RDWR | _O_WRONLY)) ? _O_RDWR : _O_RDONLY));
    if (fd < 0) {
        CloseHandle(h);
        errno = EMFILE;
        return -1;
    }
    if (fd < MAX_FDS) {
        free(fd_path[fd]);
        fd_path[fd] = strdup(path);
    }
    return fd;
}

int nt_dup(int fd)
{
    int copy = _dup(fd);
    if (copy >= 0 && copy < MAX_FDS && fd >= 0 && fd < MAX_FDS && fd_path[fd]) {
        free(fd_path[copy]);
        fd_path[copy] = strdup(fd_path[fd]);
    }
    return copy;
}

int nt_close(int fd)
{
    if (fd >= 0 && fd < MAX_FDS) {
        free(fd_path[fd]);
        fd_path[fd] = NULL;
    }
    return _close(fd);
}

static HANDLE fd_handle(int fd)
{
    intptr_t h = _get_osfhandle(fd);
    if (h == -1)
        errno = EBADF;
    return (HANDLE)h;
}

int nt_fstat(int fd, struct nt_stat *st)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    return stat_handle(h, fd >= 0 && fd < MAX_FDS ? fd_path[fd] : NULL, st, 0);
}

ssize_t nt_pread(int fd, void *buf, size_t n, int64_t at)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    OVERLAPPED o = { 0 };
    o.Offset = (DWORD)at;
    o.OffsetHigh = (DWORD)((uint64_t)at >> 32);
    DWORD got = 0;
    if (!ReadFile(h, buf, n > 0x40000000 ? 0x40000000 : (DWORD)n, &got, &o))
        return GetLastError() == ERROR_HANDLE_EOF ? 0 : fail(GetLastError());
    return (ssize_t)got;
}

ssize_t nt_pwrite(int fd, const void *buf, size_t n, int64_t at)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    OVERLAPPED o = { 0 };
    o.Offset = (DWORD)at;
    o.OffsetHigh = (DWORD)((uint64_t)at >> 32);
    DWORD put = 0;
    if (!WriteFile(h, buf, n > 0x40000000 ? 0x40000000 : (DWORD)n, &put, &o))
        return fail(GetLastError());
    return (ssize_t)put;
}

int nt_ftruncate(int fd, int64_t size)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    FILE_END_OF_FILE_INFO e;
    e.EndOfFile.QuadPart = size;
    return SetFileInformationByHandle(h, FileEndOfFileInfo, &e, sizeof e) ? 0 : fail(GetLastError());
}

/* ---- changes ----------------------------------------------------------- */

int nt_chmod(const char *path, unsigned mode)
{
    return write_mode(path, mode);
}

int nt_fchmod(int fd, unsigned mode)
{
    if (fd < 0 || fd >= MAX_FDS || !fd_path[fd]) {
        errno = EBADF;
        return -1;
    }
    return write_mode(fd_path[fd], mode);
}

int nt_set_mtime(const char *path, int64_t t)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return -1;
    HANDLE h = CreateFileW(w, FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    uint64_t v = (uint64_t)(t + 11644473600LL) * 10000000ull;   /* 100 ns since 1601 */
    FILETIME m = { (DWORD)v, (DWORD)(v >> 32) };
    BOOL ok = SetFileTime(h, NULL, NULL, &m);
    DWORD e = GetLastError();
    CloseHandle(h);
    return ok ? 0 : fail(e);
}

int nt_mkdir(const char *path, unsigned mode)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return -1;
    if (!CreateDirectoryW(w, NULL))
        return fail(GetLastError());
    write_mode(path, mode);             /* (the folder is there either way) */
    return 0;
}

int nt_rmdir(const char *path)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return -1;
    return RemoveDirectoryW(w) ? 0 : fail(GetLastError());
}

/* Deleted as POSIX does: gone from its folder at once, readable through
   what has it open. */
int nt_unlink(const char *path)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return -1;
    HANDLE h = CreateFileW(w, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    ULONG flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
                  FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
    BOOL ok = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)NT_DISPOSITION_EX, &flags,
                                         sizeof flags);
    if (!ok) {                          /* not NTFS, or an older Windows */
        FILE_DISPOSITION_INFO d = { TRUE };
        ok = SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d);
    }
    DWORD e = GetLastError();
    CloseHandle(h);
    return ok ? 0 : fail(e);
}

/* Renamed as POSIX does: over what is there, even if it is open. */
int nt_rename(const char *from, const char *to)
{
    static WCHAR wf[WPATH], wt[WPATH];
    if (wpath(from, NULL, wf) < 0 || wpath(to, NULL, wt) < 0)
        return -1;
    HANDLE h = CreateFileW(wf, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                           NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    size_t tl = wcslen(wt);
    size_t size = sizeof(FILE_RENAME_INFO) + tl * sizeof(WCHAR);
    FILE_RENAME_INFO *ri = calloc(1, size);
    BOOL ok = FALSE;
    if (ri) {
        /* FileRenameInfoEx's first field is a flags word where
           FileRenameInfo has ReplaceIfExists (a BOOLEAN, then padding). */
        *(ULONG *)ri = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
        ri->FileNameLength = (DWORD)(tl * sizeof(WCHAR));
        memcpy(ri->FileName, wt, tl * sizeof(WCHAR));
        ok = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)NT_RENAME_EX, ri, (DWORD)size);
        free(ri);
    }
    CloseHandle(h);
    if (ok)
        return 0;
    return MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING) ? 0 : fail(GetLastError());
}

int nt_symlink(const char *target, const char *path)
{
    static WCHAR w[WPATH];
    size_t tl = strlen(target);
    if (tl > LINK_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (wpath(path, NULL, w) < 0)
        return -1;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_SYSTEM, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    DWORD put1 = 0, put2 = 0;
    BOOL ok = WriteFile(h, LINK_MAGIC, sizeof LINK_MAGIC - 1, &put1, NULL) &&
              WriteFile(h, target, (DWORD)tl, &put2, NULL);
    DWORD e = GetLastError();
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(w);
        return fail(e);
    }
    return 0;
}

ssize_t nt_readlink(const char *path, char *buf, size_t size)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return -1;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    BY_HANDLE_FILE_INFORMATION fi;
    ssize_t n = -1;
    if (GetFileInformationByHandle(h, &fi) && !(fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        n = link_target(h, buf, size);
    CloseHandle(h);
    if (n < 0)
        errno = EINVAL;                 /* not a link */
    return n;
}

/* ---- folders ----------------------------------------------------------- */

struct nt_dir {
    HANDLE find;
    WIN32_FIND_DATAW data;
    int have;                           /* data holds an entry not yet read */
    struct nt_dirent entry;
};

NT_DIR *nt_opendir(const char *path)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return NULL;
    if (wcslen(w) + 2 >= WPATH) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    wcscat(w, L"\\*");
    NT_DIR *d = calloc(1, sizeof *d);
    if (!d) {
        errno = ENOMEM;
        return NULL;
    }
    d->find = FindFirstFileExW(w, FindExInfoBasic, &d->data, FindExSearchNameMatch, NULL, 0);
    if (d->find == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        free(d);
        if (e == ERROR_FILE_NOT_FOUND)  /* (an empty drive's root) */
            e = ERROR_PATH_NOT_FOUND;
        fail(e);
        return NULL;
    }
    d->have = 1;
    return d;
}

struct nt_dirent *nt_readdir(NT_DIR *d)
{
    for (;;) {
        if (!d->have && !FindNextFileW(d->find, &d->data))
            return NULL;
        d->have = 0;
        if (name_utf8(d->data.cFileName, d->entry.d_name, sizeof d->entry.d_name) == 0)
            return &d->entry;
    }
}

int nt_closedir(NT_DIR *d)
{
    FindClose(d->find);
    free(d);
    return 0;
}

/* ---- the rest ---------------------------------------------------------- */

int nt_statvfs(const char *path, struct nt_statvfs *v)
{
    static WCHAR w[WPATH];
    if (wpath(path, NULL, w) < 0)
        return -1;
    ULARGE_INTEGER avail, total, free_bytes;
    if (!GetDiskFreeSpaceExW(w, &avail, &total, &free_bytes))
        return fail(GetLastError());
    v->f_frsize = 4096;
    v->f_blocks = total.QuadPart / 4096;
    v->f_bfree = free_bytes.QuadPart / 4096;
    v->f_bavail = avail.QuadPart / 4096;
    v->f_files = v->f_blocks;           /* NTFS has no fixed number of files */
    v->f_ffree = v->f_bfree;
    return 0;
}

/* The folder's full path, with '/'; it is then the served one. */
char *nt_realpath(const char *path, char *out)
{
    static WCHAR w[WPATH], full[WPATH];
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, WPATH);
    if (n <= 0) {
        errno = EINVAL;
        return NULL;
    }
    DWORD len = GetFullPathNameW(w, WPATH, full, NULL);
    if (len == 0 || len >= WPATH) {
        fail(GetLastError());
        return NULL;
    }
    if (GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) {
        fail(GetLastError());
        return NULL;
    }
    while (len > 3 && full[len - 1] == L'\\')
        full[--len] = 0;
    if (WideCharToMultiByte(CP_UTF8, 0, full, -1, out, 4096, NULL, NULL) <= 0) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    for (char *p = out; *p; p++)
        if (*p == '\\')
            *p = '/';
    snprintf(served, sizeof served, "%s", out);
    served_len = strlen(served);
    return out;
}

char *nt_strsep(char **s, const char *delim)
{
    char *start = *s;
    if (!start)
        return NULL;
    char *end = start + strcspn(start, delim);
    if (*end) {
        *end = 0;
        *s = end + 1;
    } else {
        *s = NULL;
    }
    return start;
}
