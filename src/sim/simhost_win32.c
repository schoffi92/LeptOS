/*
 * simhost_win32.c: simhost.h on Windows (10, version 1803 or later).
 *
 *   connections    AF_UNIX stream sockets, which Winsock has had since
 *                  1803: a path, as on Linux; WSAPoll to wait
 *   shared memory  named file mappings ("Local\leptos-sim-<kernel>-<id>"):
 *                  the kernel's handle keeps one until it is released, a
 *                  program's view keeps it while mapped
 *   programs       a spawned program's bytes written to a file in the temp
 *                  folder and started with CreateProcess; the file goes
 *                  when the program has ended. A watcher thread waits for
 *                  them to end and tells the kernel's poll loop over a
 *                  socket of its own
 *   futexes        WaitOnAddress / WakeByAddress (one process's words)
 *
 * Built with MinGW-w64 (mk/sim.mk, SIM_HOST=windows).
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "simhost.h"

/* afunix.h, which this MinGW does not have. */
struct sockaddr_un {
    ADDRESS_FAMILY sun_family;
    char sun_path[108];
};
#ifndef SIO_AF_UNIX_GETPEERPID
#define SIO_AF_UNIX_GETPEERPID _WSAIOR(IOC_VENDOR, 256)
#endif

uint64_t host_now_ns(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    uint64_t s = (uint64_t)(now.QuadPart / freq.QuadPart);
    uint64_t rest = (uint64_t)(now.QuadPart % freq.QuadPart);
    return s * 1000000000ull + rest * 1000000000ull / (uint64_t)freq.QuadPart;
}

void host_sleep_ms(uint64_t ms)
{
    Sleep(ms ? (DWORD)(ms > 0xFFFFFFF0u ? 0xFFFFFFF0u : ms) : 0);
}

/* ---- connections -------------------------------------------------------- */

static INIT_ONCE wsa_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK wsa_start(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
}

/* A socket of ours: Winsock started, not handed down to programs we start
   (they inherit only their standard handles). */
static SOCKET new_socket(void)
{
    InitOnceExecuteOnce(&wsa_once, wsa_start, NULL, NULL);
    SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s != INVALID_SOCKET)
        SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    return s;
}

static int unix_addr(const char *path, struct sockaddr_un *a)
{
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(a->sun_path))
        return -1;
    strcpy(a->sun_path, path);
    return 0;
}

static void nonblocking(SOCKET s)
{
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}

host_sock host_listen(const char *path, const char **why)
{
    static char msg[64];
    struct sockaddr_un a;
    if (unix_addr(path, &a) < 0) {
        *why = "the path is too long";
        return -1;
    }
    SOCKET s = new_socket();
    DeleteFileA(path);
    if (s == INVALID_SOCKET || bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 ||
        listen(s, 64) != 0) {
        snprintf(msg, sizeof(msg), "Winsock error %d (Windows 10 1803 or later?)",
                 WSAGetLastError());
        *why = msg;
        if (s != INVALID_SOCKET)
            closesocket(s);
        return -1;
    }
    nonblocking(s);
    return (host_sock)s;
}

host_sock host_accept(host_sock listener)
{
    SOCKET s = accept((SOCKET)listener, NULL, NULL);
    if (s == INVALID_SOCKET)
        return -1;
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    nonblocking(s);
    return (host_sock)s;
}

host_sock host_connect(const char *path)
{
    struct sockaddr_un a;
    if (unix_addr(path, &a) < 0)
        return -1;
    SOCKET s = new_socket();
    if (s == INVALID_SOCKET)
        return -1;
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        closesocket(s);
        return -1;
    }
    return (host_sock)s;
}

void host_sock_close(host_sock s)
{
    closesocket((SOCKET)s);
}

void host_unlink(const char *path)
{
    DeleteFileA(path);
}

long host_send(host_sock s, const void *buf, size_t len)
{
    int n = send((SOCKET)s, buf, len > 0x40000000 ? 0x40000000 : (int)len, 0);
    if (n == SOCKET_ERROR)
        return WSAGetLastError() == WSAEWOULDBLOCK ? HOST_AGAIN : -1;
    return n;
}

long host_recv(host_sock s, void *buf, size_t len)
{
    int n = recv((SOCKET)s, buf, len > 0x40000000 ? 0x40000000 : (int)len, 0);
    if (n == SOCKET_ERROR)
        return WSAGetLastError() == WSAEWOULDBLOCK ? HOST_AGAIN : -1;
    return n;
}

int host_poll(const host_sock *s, int n, int *ready, int timeout_ms)
{
    WSAPOLLFD local[64], *fds = n <= 64 ? local : malloc((size_t)n * sizeof(*fds));
    if (!fds)
        return -1;
    for (int i = 0; i < n; i++)
        fds[i] = (WSAPOLLFD){ .fd = (SOCKET)s[i], .events = POLLRDNORM };
    int r = WSAPoll(fds, (ULONG)n, timeout_ms);
    for (int i = 0; i < n; i++)
        ready[i] = r > 0 && fds[i].revents != 0;
    if (fds != local)
        free(fds);
    return r == SOCKET_ERROR ? -1 : r;
}

const char *host_runtime_dir(void)
{
    static char dir[MAX_PATH + 1];
    if (!dir[0]) {
        DWORD n = GetTempPathA(sizeof(dir), dir);
        if (n == 0 || n >= sizeof(dir))
            strcpy(dir, "C:\\Windows\\Temp\\");
        size_t len = strlen(dir);
        if (len > 3 && (dir[len - 1] == '\\' || dir[len - 1] == '/'))
            dir[len - 1] = 0;
    }
    return dir;
}

/* ---- shared memory ------------------------------------------------------ */

void host_shm_name(char *out, size_t size, uint64_t kernel, uint64_t id)
{
    snprintf(out, size, "Local\\leptos-sim-%llu-%llu", (unsigned long long)kernel,
             (unsigned long long)id);
}

int host_shm_create(const char *name, uint64_t size, intptr_t *keep)
{
    HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                  (DWORD)(size >> 32), (DWORD)size, name);
    if (!h)
        return -1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return -1;
    }
    SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
    *keep = (intptr_t)h;
    return 0;
}

void host_shm_remove(const char *name, intptr_t keep)
{
    (void)name;
    if (keep)
        CloseHandle((HANDLE)keep);      /* the pages go with the last view */
}

void *host_shm_map(const char *name, uint64_t size, int read_only)
{
    HANDLE h = OpenFileMappingA(read_only ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!h)
        return NULL;
    void *p = MapViewOfFile(h, read_only ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS, 0, 0,
                            (SIZE_T)size);
    CloseHandle(h);                     /* the view keeps the object */
    return p;
}

void host_shm_unmap(void *addr, uint64_t size)
{
    (void)size;
    UnmapViewOfFile(addr);
}

/* ---- programs ----------------------------------------------------------- */

/* What host_start started: its process and its program's file, until the
   kernel has heard it ended. The watcher thread waits on the handles. */
struct child {
    uint64_t pid;
    HANDLE process;
    char *file;
    int ended;
    struct child *next;
};

static CRITICAL_SECTION lock;
static INIT_ONCE lock_once = INIT_ONCE_STATIC_INIT;
static struct child *children;
static HANDLE changed;                  /* the list changed: wait again */
static SOCKET events_out = INVALID_SOCKET, events_in = INVALID_SOCKET;
static char **leftovers;                /* files not removed yet */
static size_t nleft;
static HANDLE job;                      /* ends them all if the kernel ends */

static BOOL CALLBACK lock_start(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&lock);
    return TRUE;
}

static void lock_children(void)
{
    InitOnceExecuteOnce(&lock_once, lock_start, NULL, NULL);
    EnterCriticalSection(&lock);
}

static void unlock_children(void)
{
    LeaveCriticalSection(&lock);
}

static void remove_file(char *file)
{
    for (int tries = 0; tries < 20; tries++) {
        if (DeleteFileA(file) || GetLastError() == ERROR_FILE_NOT_FOUND) {
            free(file);
            return;
        }
        Sleep(5);                       /* the loader may still hold it */
    }
    char **l = realloc(leftovers, (nleft + 1) * sizeof(char *));
    if (l) {
        leftovers = l;
        leftovers[nleft++] = file;
    } else {
        free(file);
    }
}

int host_is_program(const uint8_t *image, size_t size)
{
    return size >= 2 && image[0] == 'M' && image[1] == 'Z';
}

host_image host_image_make(const char *name, uint64_t tag, const uint8_t *image, size_t size)
{
    char path[MAX_PATH + 64];
    snprintf(path, sizeof(path), "%s\\leptos-sim-%lu-%llu-%s.exe", host_runtime_dir(),
             (unsigned long)GetCurrentProcessId(), (unsigned long long)tag, name);
    for (char *q = path + strlen(host_runtime_dir()) + 1; *q; q++)
        if (strchr("<>:\"/\\|?*", *q))
            *q = '_';
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return -1;
    int ok = 1;
    for (size_t done = 0; done < size && ok;) {
        DWORD n = 0, want = size - done > 0x10000000 ? 0x10000000 : (DWORD)(size - done);
        ok = WriteFile(f, image + done, want, &n, NULL) && n > 0;
        done += n;
    }
    CloseHandle(f);
    if (!ok) {
        DeleteFileA(path);
        return -1;
    }
    return (host_image)_strdup(path);
}

void host_image_free(host_image img)
{
    if (img != -1 && img)
        remove_file((char *)img);
}

/* One argument, quoted the way the C runtime's command-line parser reads
   it back (backslashes doubled only before a quote). */
static size_t quote_arg(char *out, const char *a)
{
    size_t n = 0;
    int plain = *a != 0;
    for (const char *q = a; *q && plain; q++)
        if (*q == ' ' || *q == '\t' || *q == '"' || *q == '\n' || *q == '\v')
            plain = 0;
    if (plain) {
        size_t len = strlen(a);
        if (out)
            memcpy(out, a, len);
        return len;
    }
    if (out)
        out[n] = '"';
    n++;
    for (const char *q = a;; q++) {
        size_t slashes = 0;
        while (*q == '\\') {
            slashes++;
            q++;
        }
        size_t times = !*q ? slashes * 2 : *q == '"' ? slashes * 2 + 1 : slashes;
        for (size_t i = 0; i < times; i++, n++)
            if (out)
                out[n] = '\\';
        if (!*q)
            break;
        if (out)
            out[n] = *q;
        n++;
    }
    if (out)
        out[n] = '"';
    return n + 1;
}

static char *command_line(char *const argv[])
{
    size_t len = 1;
    for (int i = 0; argv[i]; i++)
        len += quote_arg(NULL, argv[i]) + 1;
    char *cmd = malloc(len), *at = cmd;
    if (!cmd)
        return NULL;
    for (int i = 0; argv[i]; i++) {
        if (i)
            *at++ = ' ';
        at += quote_arg(at, argv[i]);
    }
    *at = 0;
    return cmd;
}

static char *env_block(char *const env[])
{
    size_t len = 2;
    for (int i = 0; env[i]; i++)
        len += strlen(env[i]) + 1;
    char *b = malloc(len), *at = b;
    if (!b)
        return NULL;
    for (int i = 0; env[i]; i++) {
        size_t n = strlen(env[i]) + 1;
        memcpy(at, env[i], n);
        at += n;
    }
    *at++ = 0;
    *at = 0;
    return b;
}

static void tell_kernel(void)
{
    if (events_out != INVALID_SOCKET)
        send(events_out, "c", 1, 0);
}

/* Waits for started programs to end; tells the kernel when one has. */
static DWORD WINAPI watcher(LPVOID arg)
{
    (void)arg;
    for (;;) {
        HANDLE h[MAXIMUM_WAIT_OBJECTS];
        struct child *who[MAXIMUM_WAIT_OBJECTS];
        DWORD n = 0;
        int more = 0;
        h[n++] = changed;
        lock_children();
        for (struct child *c = children; c; c = c->next) {
            if (c->ended)
                continue;
            if (n == MAXIMUM_WAIT_OBJECTS) {
                more = 1;               /* the rest: looked at in turn below */
                break;
            }
            who[n] = c;
            h[n++] = c->process;
        }
        unlock_children();
        DWORD r = WaitForMultipleObjects(n, h, FALSE, more ? 20 : INFINITE);
        int ended = 0;
        lock_children();
        if (r > WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + n) {
            who[r - WAIT_OBJECT_0]->ended = 1;
            ended = 1;
        }
        if (more || r == WAIT_TIMEOUT)
            for (struct child *c = children; c; c = c->next)
                if (!c->ended && WaitForSingleObject(c->process, 0) == WAIT_OBJECT_0) {
                    c->ended = 1;
                    ended = 1;
                }
        unlock_children();
        if (ended)
            tell_kernel();
    }
    return 0;
}

/* What a kernel that was killed left in the temp folder (its programs'
   files, its socket): leptos-sim-<kernel pid>-..., removed when that
   kernel is not running. */
static void sweep_temp(void)
{
    char pattern[MAX_PATH + 32], path[MAX_PATH + 300];
    snprintf(pattern, sizeof(pattern), "%s\\leptos-sim-*", host_runtime_dir());
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pattern, &fd);
    if (f == INVALID_HANDLE_VALUE)
        return;
    do {
        unsigned long pid = strtoul(fd.cFileName + 11, NULL, 10);
        if (!pid || pid == GetCurrentProcessId())
            continue;
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
        int running = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
        if (h)
            CloseHandle(h);
        if (!running) {
            snprintf(path, sizeof(path), "%s\\%s", host_runtime_dir(), fd.cFileName);
            DeleteFileA(path);
        }
    } while (FindNextFileA(f, &fd));
    FindClose(f);
}

/* The kernel's end of a connected pair: a listener on a temporary path,
   connected to itself, the path removed. */
host_sock host_child_events(void)
{
    if (events_in != INVALID_SOCKET)
        return (host_sock)events_in;
    sweep_temp();
    char path[MAX_PATH + 64];
    snprintf(path, sizeof(path), "%s\\leptos-sim-%lu.events", host_runtime_dir(),
             (unsigned long)GetCurrentProcessId());
    const char *why;
    host_sock l = host_listen(path, &why);
    if (l < 0)
        return -1;
    u_long off = 0;
    ioctlsocket((SOCKET)l, FIONBIO, &off);
    host_sock out = host_connect(path);
    SOCKET in = out < 0 ? INVALID_SOCKET : accept((SOCKET)l, NULL, NULL);
    closesocket((SOCKET)l);
    DeleteFileA(path);
    if (in == INVALID_SOCKET) {
        if (out >= 0)
            closesocket((SOCKET)out);
        return -1;
    }
    SetHandleInformation((HANDLE)in, HANDLE_FLAG_INHERIT, 0);
    nonblocking(in);
    events_out = (SOCKET)out;
    events_in = in;
    changed = CreateEventA(NULL, FALSE, FALSE, NULL);
    HANDLE t = CreateThread(NULL, 0, watcher, NULL, 0, NULL);
    if (!changed || !t)
        return -1;
    CloseHandle(t);
    return (host_sock)events_in;
}

/* Every program the kernel starts is in one job that Windows ends when
   the kernel's handle to it closes: when the kernel ends, however it does,
   so do they (on Linux, their connections break and they stop). */
static void make_job(void)
{
    job = CreateJobObjectA(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { 0 };
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li,
                                        sizeof(li))) {
        CloseHandle(job);
        job = NULL;
    }
}

uint64_t host_start(host_image img, char *const argv[], char *const env[])
{
    char *file = (char *)img;
    if (!job)
        make_job();
    char *cmd = command_line(argv), *block = env_block(env);
    STARTUPINFOA si = { .cb = sizeof(si), .dwFlags = STARTF_USESTDHANDLES };
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE std[3] = { si.hStdInput, si.hStdOutput, si.hStdError };
    for (int i = 0; i < 3; i++)
        if (std[i] && std[i] != INVALID_HANDLE_VALUE)
            SetHandleInformation(std[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    PROCESS_INFORMATION pi;
    BOOL ok = cmd && block && CreateProcessA(file, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED,
                                             block, NULL, &si, &pi);
    if (!ok)
        fprintf(stderr, "simkernel: cannot start %s: Windows error %lu\n", argv[0],
                (unsigned long)GetLastError());
    free(cmd);
    free(block);
    if (!ok) {
        host_image_free(img);
        return 0;
    }
    if (job)
        AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);           /* in the job before it runs */
    CloseHandle(pi.hThread);
    struct child *c = calloc(1, sizeof(*c));
    c->pid = pi.dwProcessId;
    c->process = pi.hProcess;
    c->file = file;
    lock_children();
    c->next = children;
    children = c;
    unlock_children();
    if (changed)
        SetEvent(changed);
    return c->pid;
}

void host_kill(uint64_t pid)
{
    lock_children();
    HANDLE h = NULL;
    for (struct child *c = children; c; c = c->next)
        if (c->pid == pid && !c->ended && !h &&
            DuplicateHandle(GetCurrentProcess(), c->process, GetCurrentProcess(), &h, 0,
                            FALSE, DUPLICATE_SAME_ACCESS))
            TerminateProcess(h, 137);   /* 128 + SIGKILL, as on Linux */
    unlock_children();
    /* TerminateProcess only starts the end: wait for it, as a SIGKILL is
       final (the kernel closes its connections next). */
    if (h) {
        WaitForSingleObject(h, 1000);
        CloseHandle(h);
    }
}

uint64_t host_reap(uint64_t *code, int *crashed)
{
    char buf[64];
    while (recv(events_in, buf, sizeof(buf), 0) > 0)
        ;
    struct child *found = NULL;
    lock_children();
    for (struct child **l = &children; *l; l = &(*l)->next)
        if ((*l)->ended) {
            found = *l;
            *l = found->next;
            break;
        }
    unlock_children();
    if (!found)
        return 0;
    DWORD st = 0;
    GetExitCodeProcess(found->process, &st);
    /* A crash ends a program with an exception code (0xC0000005 and the
       like): reported as the signal Linux would have sent. */
    *crashed = st >= 0xC0000000u;
    *code = !*crashed ? (st & 0xFF) : st == 0xC0000005u ? 128 + 11 : 128 + 6;
    CloseHandle(found->process);
    remove_file(found->file);
    uint64_t pid = found->pid;
    free(found);
    return pid;
}

uint64_t host_peer_pid(host_sock s, uint64_t claimed)
{
    ULONG pid = 0;
    DWORD got = 0;
    if (WSAIoctl((SOCKET)s, SIO_AF_UNIX_GETPEERPID, NULL, 0, &pid, sizeof(pid), &got,
                 NULL, NULL) == 0 && pid)
        return pid;
    return claimed;                     /* an older Windows: take its word */
}

uint64_t host_cpu_ticks(uint64_t pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h)
        return 0;
    FILETIME created, ended, kernel, user;
    uint64_t t = 0;
    if (GetProcessTimes(h, &created, &ended, &kernel, &user)) {
        uint64_t k = (uint64_t)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime;
        uint64_t u = (uint64_t)user.dwHighDateTime << 32 | user.dwLowDateTime;
        t = (k + u) / 100000;           /* 100 ns units */
    }
    CloseHandle(h);
    return t;
}

/* Host variables a simulated program still needs: Windows's own (Winsock
   will not start without SystemRoot), the temp folder, SDL's. Not PATH:
   a LeptOS program has LeptOS's. */
int host_var_passes(const char *e)
{
    static const char *const vars[] = {
        "SystemRoot", "SystemDrive", "windir", "TEMP", "TMP", "NUMBER_OF_PROCESSORS",
        "PROCESSOR_ARCHITECTURE", NULL,
    };
    for (int i = 0; vars[i]; i++) {
        size_t n = strlen(vars[i]);
        if (_strnicmp(e, vars[i], n) == 0 && e[n] == '=')
            return 1;
    }
    return strncmp(e, "SDL_", 4) == 0 || strncmp(e, "LEPTOS_SIM_", 11) == 0;
}

uint64_t host_self_pid(void)
{
    return GetCurrentProcessId();
}

int host_setenv(const char *name, const char *value)
{
    return _putenv_s(name, value) == 0 ? 0 : -1;
}

void host_cleanup(void)
{
    lock_children();
    for (struct child *c = children; c; c = c->next)
        if (!c->ended)
            TerminateProcess(c->process, 137);
    for (struct child *c = children; c; c = c->next)
        WaitForSingleObject(c->process, 1000);
    unlock_children();
    for (struct child *c = children, *next; c; c = next) {
        next = c->next;
        CloseHandle(c->process);
        remove_file(c->file);
        free(c);
    }
    children = NULL;
    for (size_t i = 0; i < nleft; i++)
        if (!DeleteFileA(leftovers[i]))
            fprintf(stderr, "simkernel: could not remove %s\n", leftovers[i]);
}

/* ---- memory, random bytes, the machine ---------------------------------- */

void *host_mem_alloc(void *hint, uint64_t size)
{
    void *p = hint ? VirtualAlloc(hint, (SIZE_T)size, MEM_RESERVE | MEM_COMMIT,
                                  PAGE_READWRITE) : NULL;
    if (!p)
        p = VirtualAlloc(NULL, (SIZE_T)size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    return p;
}

/* All of a region host_mem_alloc made is given back; a part of one is
   decommitted (Windows cannot give back half a reservation). */
int host_mem_free(void *addr, uint64_t size)
{
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(addr, &mi, sizeof(mi)) || mi.State == MEM_FREE)
        return -1;
    if (mi.AllocationBase == addr && size >= mi.RegionSize)
        return VirtualFree(addr, 0, MEM_RELEASE) ? 0 : -1;
    return VirtualFree(addr, (SIZE_T)size, MEM_DECOMMIT) ? 0 : -1;
}

int host_mem_protect(void *addr, uint64_t size, int write, int exec)
{
    DWORD prot = exec ? (write ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ) :
                 write ? PAGE_READWRITE : PAGE_READONLY;
    DWORD old;
    return VirtualProtect(addr, (SIZE_T)size, prot, &old) ? 0 : -1;
}

int host_random(void *buf, size_t len)
{
    return BCryptGenRandom(NULL, buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0 ? 0 : -1;
}

void host_mem_info(uint64_t *total_kib, uint64_t *free_kib)
{
    MEMORYSTATUSEX m = { .dwLength = sizeof(m) };
    GlobalMemoryStatusEx(&m);
    *total_kib = m.ullTotalPhys / 1024;
    *free_kib = m.ullAvailPhys / 1024;
}

/* ---- futexes ------------------------------------------------------------ */

int host_futex_wait(volatile uint32_t *word, uint32_t expected, uint64_t ms)
{
    if (*word != expected)
        return 1;
    DWORD wait = ms ? (DWORD)(ms > 0xFFFFFFF0u ? 0xFFFFFFF0u : ms) : INFINITE;
    if (WaitOnAddress(word, &expected, sizeof(expected), wait))
        return 0;                       /* woken, or a spurious wake */
    return GetLastError() == ERROR_TIMEOUT ? 2 : 0;
}

long host_futex_wake(volatile uint32_t *word, uint64_t count)
{
    if (count == 1)
        WakeByAddressSingle((PVOID)word);
    else if (count)
        WakeByAddressAll((PVOID)word);
    return 0;                           /* Windows does not say how many */
}

/* ---- this program ------------------------------------------------------- */

const char *host_program_name(void)
{
    static char name[MAX_PATH + 1];
    if (!name[0]) {
        char path[MAX_PATH + 1];
        DWORD n = GetModuleFileNameA(NULL, path, sizeof(path) - 1);
        path[n < sizeof(path) ? n : 0] = 0;
        const char *base = path;
        for (const char *q = path; *q; q++)
            if (*q == '\\' || *q == '/')
                base = q + 1;
        snprintf(name, sizeof(name), "%s", base);
        size_t len = strlen(name);
        if (len > 4 && _stricmp(name + len - 4, ".exe") == 0)
            name[len - 4] = 0;
        /* A spawned program runs from leptos-sim-<kernel>-<tag>-<name>.exe:
           its name is the last part. */
        if (strncmp(name, "leptos-sim-", 11) == 0) {
            const char *q = name + 11;
            for (int dashes = 0; *q && dashes < 2; q++)
                if (*q == '-')
                    dashes++;
            memmove(name, q, strlen(q) + 1);
        }
    }
    return name;
}

static void (*quit_fn)(void);

static BOOL WINAPI on_console(DWORD event)
{
    (void)event;
    if (!quit_fn)
        return FALSE;
    quit_fn();
    tell_kernel();                      /* out of its wait */
    return TRUE;
}

void host_on_quit(void (*fn)(void))
{
    quit_fn = fn;
    SetConsoleCtrlHandler(on_console, TRUE);
}
