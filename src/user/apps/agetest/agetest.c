/*
 * agetest - boot checks of /bin/age and /bin/age-keygen, against files age
 * 1.4.0 made on the build machine (src/packs/tests/age/, in
 * /apps/tests/share/age/; test keys only):
 *
 *   agekey.txt, agekey.pub    an X25519 key pair (age-keygen -pq=false)
 *   message.txt.age / .asc    message.txt encrypted to it, plain and armored
 *   lines.age                 70000 bytes of numbered lines (two chunks),
 *                             which this test makes again to compare
 *   pass16.age, pass18.age    message.txt with the passphrase "leptos",
 *                             work factors 16 and 18 (age's default)
 *   pqonly.age                encrypted to a post-quantum key only
 *
 * Then round trips on LeptOS: a new key, a 200000-byte file, a passphrase,
 * armor; and a changed byte refused. Each program runs as a person would
 * run it, its output in files, a passphrase given on its input. Prints
 * PASS/FAIL lines.
 */
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define FIX "/apps/tests/share/age"
#define DIR "/tmp/agetest"

extern char **environ;

static int failures;
static char err[2048];                  /* the last command's stderr */

static void check(int ok, const char *what)
{
    printf("agetest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("agetest:   it said: \"%s\"\n", err);
        failures++;
    }
}

static unsigned char *load(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    *len = 0;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) == (size_t)n) {
        b[n] = 0;
        *len = (size_t)n;
    }
    fclose(f);
    return b;
}

static void save(const char *path, const void *b, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(b, 1, len, f);
        fclose(f);
    }
}

/* The two files the same? */
static int same(const char *a, const char *b)
{
    size_t la, lb;
    unsigned char *x = load(a, &la), *y = load(b, &lb);
    int r = x && y && la == lb && memcmp(x, y, la) == 0;
    free(x);
    free(y);
    return r;
}

/* Run program (NULL-terminated arguments) with stdin from `input` (or
   /dev/null) and stdout into `output` (or a scratch file); its stderr
   ends up in err[]. Returns the exit code. */
static int run(const char *program, const char *input, const char *output, ...)
{
    char *args[16] = { strrchr(program, '/') + 1 };
    int n = 1;
    va_list ap;
    va_start(ap, output);
    for (char *a; n < 15 && (a = va_arg(ap, char *));)
        args[n++] = a;
    va_end(ap);
    args[n] = NULL;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, input ? input : "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, output ? output : DIR "/stdout", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_addopen(&fa, 2, DIR "/stderr", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t pid;
    int st = -1;
    if (posix_spawn(&pid, program, &fa, NULL, args, environ) != 0 || waitpid(pid, &st, 0) < 0)
        st = -1;
    posix_spawn_file_actions_destroy(&fa);
    size_t len;
    unsigned char *e = load(DIR "/stderr", &len);
    snprintf(err, sizeof err, "%s", e ? (char *)e : "");
    free(e);
    err[strcspn(err, "\n")] = 0;
    return st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

#define AGE "/bin/age"
#define KEYGEN "/bin/age-keygen"

int main(void)
{
    mkdir(DIR, 0755);

    /* Files age made. */
    check(run(AGE, NULL, DIR "/m1", "-d", "-i", FIX "/agekey.txt", FIX "/message.txt.age", NULL) == 0 &&
              same(DIR "/m1", FIX "/message.txt"),
          "decrypt a file age encrypted");
    check(run(AGE, NULL, DIR "/m2", "-d", "-i", FIX "/agekey.txt", FIX "/message.txt.asc", NULL) == 0 &&
              same(DIR "/m2", FIX "/message.txt"),
          "decrypt an armored one");
    static char lines[80000];
    size_t ln = 0;
    for (int i = 0; ln < 70000; i++)
        ln += (size_t)snprintf(lines + ln, sizeof lines - ln, "line %06d of the age chunk test\n", i);
    save(DIR "/lines.txt", lines, 70000);
    check(run(AGE, NULL, DIR "/lines.out", "-d", "-o", DIR "/lines.out2", "-i", FIX "/agekey.txt",
              FIX "/lines.age", NULL) == 0 &&
              same(DIR "/lines.out2", DIR "/lines.txt"),
          "decrypt two chunks (70000 bytes), with -o");
    save(DIR "/pw", "leptos\n", 7);
    check(run(AGE, DIR "/pw", DIR "/m3", "-d", FIX "/pass16.age", NULL) == 0 && same(DIR "/m3", FIX "/message.txt"),
          "decrypt age's passphrase file (work factor 16)");
    save(DIR "/badpw", "nope\n", 5);
    check(run(AGE, DIR "/badpw", DIR "/m4", "-d", FIX "/pass16.age", NULL) != 0 &&
              strstr(err, "incorrect passphrase"),
          "a wrong passphrase is refused");
    int r = run(AGE, DIR "/pw", DIR "/m5", "-d", FIX "/pass18.age", NULL);
    check((r == 0 && same(DIR "/m5", FIX "/message.txt")) || (r != 0 && strstr(err, "256 MiB")),
          "age's default work factor 18: opened, or refused for its 256 MiB");
    check(run(AGE, NULL, DIR "/m6", "-d", "-i", FIX "/agekey.txt", FIX "/pqonly.age", NULL) != 0 &&
              strstr(err, "post-quantum"),
          "a file for a post-quantum key only: refused, saying why");
    size_t pl;
    unsigned char *pub = load(FIX "/agekey.pub", &pl);
    check(run(KEYGEN, NULL, DIR "/rec", "-y", FIX "/agekey.txt", NULL) == 0 && pub && same(DIR "/rec", FIX "/agekey.pub"),
          "age-keygen -y: the same recipient as age's");

    /* Round trips here. */
    unlink(DIR "/key.txt");
    check(run(KEYGEN, NULL, NULL, "-o", DIR "/key.txt", NULL) == 0 && strstr(err, "Public key: age1"),
          "age-keygen -o: a new key, its public key on stderr");
    check(run(KEYGEN, NULL, NULL, "-o", DIR "/key.txt", NULL) != 0, "age-keygen never overwrites a key");
    char rec[128] = "";
    if (run(KEYGEN, NULL, DIR "/key.pub", "-y", DIR "/key.txt", NULL) == 0) {
        size_t n;
        unsigned char *t = load(DIR "/key.pub", &n);
        if (t)
            snprintf(rec, sizeof rec, "%.*s", (int)strcspn((char *)t, "\n"), (char *)t);
        free(t);
    }
    static unsigned char big[200000];
    for (size_t i = 0; i < sizeof big; i++)
        big[i] = (unsigned char)(i * 7 + (i >> 9));
    save(DIR "/big", big, sizeof big);
    check(rec[0] && run(AGE, NULL, NULL, "-r", rec, "-r", pub ? strtok((char *)pub, "\n") : "", "-o", DIR "/big.age",
                        DIR "/big", NULL) == 0 &&
              run(AGE, NULL, DIR "/big.out", "-d", "-i", DIR "/key.txt", DIR "/big.age", NULL) == 0 &&
              same(DIR "/big.out", DIR "/big"),
          "encrypt 200000 bytes to two recipients, decrypt with the new key");
    check(run(AGE, NULL, DIR "/big.out2", "-d", "-i", FIX "/agekey.txt", DIR "/big.age", NULL) == 0 &&
              same(DIR "/big.out2", DIR "/big"),
          "and with the other");
    save(DIR "/pw2", "pass word\npass word\n", 20);
    save(DIR "/pw1", "pass word\n", 10);
    check(run(AGE, DIR "/pw2", DIR "/p.asc", "-p", "-a", DIR "/big", NULL) == 0 &&
              run(AGE, DIR "/pw1", DIR "/p.out", "-d", DIR "/p.asc", NULL) == 0 && same(DIR "/p.out", DIR "/big"),
          "a passphrase round trip, armored");

    size_t bl;
    unsigned char *b = load(DIR "/big.age", &bl);
    if (b && bl > 100000) {
        b[100000] ^= 1;
        save(DIR "/bad.age", b, bl);
        check(run(AGE, NULL, DIR "/bad.out", "-d", "-i", DIR "/key.txt", DIR "/bad.age", NULL) != 0 &&
                  strstr(err, "chunk"),
              "a changed byte is refused");
    }
    free(b);
    free(pub);

    printf("agetest: %s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
