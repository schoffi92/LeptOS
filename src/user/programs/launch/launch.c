/*
 * launch - starts a program stored on the drive.
 *
 * The kernel reads no files, so starting a program from the drive takes
 * two steps: read the ELF file into our own memory through the filesystem,
 * then hand those bytes to spawn(). This is what a shell will do later.
 *
 * It runs from the kernel, early in boot: before any pack is mounted, so it
 * uses only /bin/hello (the tests in the tests pack run from launch.list).
 */

#include "rat.h"
#include "fs.h"

/* Room for the program we load (hello is far smaller). */
static uint8_t image[1024 * 1024];

/* Read a whole file into `image`; returns its size or an error. With
   `program`, the file must also have an x bit (we run as root, and root
   may run what anyone may run: any one x bit is enough). */
static int64_t load(const char *name, int program)
{
    struct fs_stat st;
    int64_t file = fs_open(name, FS_READ_ACCESS, 0, &st);
    if (file < 0)
        return file;
    uint64_t size = st.size, done = 0;
    int64_t result = size > sizeof(image) ? RAT_ENOSPC : (int64_t)size;
    if (program && !(st.mode & 0111))
        result = RAT_EACCES;
    while (result >= 0 && done < size) {
        int64_t n = fs_read((uint32_t)file, done, image + done, size - done);
        if (n <= 0)
            result = n < 0 ? n : RAT_EIO;
        done += n > 0 ? (uint64_t)n : 0;
    }
    fs_close((uint32_t)file);
    return result;
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    /* 1. A file that is not a program must be refused, even when nobody
          checks its x bit first: by the kernel, from its contents. */
    int64_t size = load("welcome.txt", 0);

    /* A file of our own without an x bit: not loaded as a program. (Not
       welcome.txt: on a drive converted from RatFS v4 every file got
       0755, so its bits say nothing.) */
    int64_t h = fs_open("/launch-noexec", FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (h >= 0) {
        fs_write((uint32_t)h, 0, "data", 4);
        fs_close((uint32_t)h);
    }
    int64_t noexec = load("/launch-noexec", 1);
    fs_delete("/launch-noexec");
    if (noexec != RAT_EACCES) {
        rat_printf("a file without an x bit was loaded as a program (%ld)!\n", noexec);
        return 1;
    }
    int64_t pid = size > 0 ? sys_spawn(image, (size_t)size, "welcome", 0, 0) : size;
    if (pid != RAT_EINVAL) {
        rat_printf("spawning a text file was not refused (%ld)!\n", pid);
        return 1;
    }

    /* 2. The hello program, from the drive. */
    size = load("/bin/hello", 1);
    if (size < 0) {
        rat_printf("cannot load 'hello' from the drive (%ld)\n", size);
        return 2;
    }
    pid = sys_spawn(image, (size_t)size, "hello-3", 0, 3);
    if (pid < 0) {
        rat_printf("spawn failed (%ld)\n", pid);
        return 3;
    }
    rat_printf("loaded 'hello' (%ld bytes) from the drive, started it as pid %ld\n", size, pid);

    int64_t code = sys_wait((uint64_t)pid);
    rat_printf("pid %ld exited with code %ld\n", pid, code);

    /* 3. Only a parent may wait, and only once. */
    int64_t again = sys_wait((uint64_t)pid);
    int64_t stranger = sys_wait(1);
    if (again != RAT_ENOPROC || stranger != RAT_ENOPROC) {
        print("wait() for a process that is not our child was not refused!\n");
        return 4;
    }
    rat_printf("text file refused as a program (%d); waiting twice or for a stranger refused (%ld, %ld)\n",
               RAT_EINVAL, again, stranger);
    /* posixtest, jsontest, ptytest and luatest used to follow here. They
       are in the tests pack now, which is mounted only later (by regd), so
       /kernel/launch.list runs them from /apps/tests. */
    return (int)code;
}
