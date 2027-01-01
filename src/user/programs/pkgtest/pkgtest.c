/*
 * pkgtest - check the state after a dynamic pkg install or remove.
 *
 *   pkgtest present   expect "hello" in the registry, mounted at /apps/hello,
 *                     and written into the registry file
 *   pkgtest absent    expect all three gone
 *
 * It is run from launch.list around "pkg install" and "pkg remove", so it
 * proves the whole runtime install path: pkg -> regd (REG_RECORD/REMOVE) ->
 * a packfs spawned and /apps/hello mounted, plus the persisted registry file.
 */

#include <rat/reg.h>
#include "rat.h"
#include "fs.h"

static char buf[65536];

static const char *find_sub(const char *hay, const char *needle)
{
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (p[i] && needle[i] && p[i] == needle[i])
            i++;
        if (!needle[i])
            return p;
    }
    return 0;
}

static int reg_has(int64_t regd, const char *name)
{
    struct reg_request rq;
    struct reg_reply rp;
    memset(&rq, 0, sizeof(rq));
    rq.op = REG_LOOKUP;
    rat_snprintf(rq.name, sizeof(rq.name), "%s", name);
    if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) < 0)
        return 0;
    return rp.status >= 0;
}

static int registry_has(const char *name)
{
    struct fs_stat st;
    int64_t h = fs_open("/var/lib/pkg/registry", FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    uint64_t n = 0;
    while (n < st.size && n < sizeof(buf) - 1) {
        int64_t r = fs_read((uint32_t)h, n, buf + n, (sizeof(buf) - 1) - (size_t)n);
        if (r <= 0)
            break;
        n += (uint64_t)r;
    }
    fs_close((uint32_t)h);
    buf[n] = '\0';
    return find_sub(buf, name) != 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    uint64_t argc = arg0;
    char **argv = (char **)arg1;
    int want = (argc >= 2 && strcmp(argv[1], "present") == 0);

    int64_t regd = -1;
    for (int i = 0; i < 300 && regd < 0; i++) {
        regd = sys_lookup("regd");
        if (regd < 0)
            sys_sleep(10);
    }
    if (regd < 0) {
        print("pkgtest: regd not running\n");
        return 1;
    }

    int in_registry = reg_has(regd, "hello");
    int in_file = registry_has("hello");

    struct fs_stat st;
    int64_t m = -1;
    int tries = want ? 300 : 1;          /* when present, packfs may still be coming up */
    for (int i = 0; i < tries && m < 0; i++) {
        m = fs_open("/apps/hello/manifest.json", FS_READ_ACCESS, 0, &st);
        if (m < 0 && want)
            sys_sleep(10);
    }
    int mounted = m >= 0;
    if (m >= 0)
        fs_close((uint32_t)m);

    int ok = want ? (in_registry && in_file && mounted)
                   : (!in_registry && !in_file && !mounted);
    if (!ok) {
        rat_printf("pkgtest: FAILED (%s): registry=%d file=%d mounted=%d\n",
                   want ? "present" : "absent", in_registry, in_file, mounted);
        return 2;
    }
    rat_printf("pkgtest: hello %s as expected (registry=%d file=%d mounted=%d)\n",
               want ? "present" : "absent", in_registry, in_file, mounted);
    return 0;
}
