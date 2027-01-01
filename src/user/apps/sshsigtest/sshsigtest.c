/*
 * sshsigtest - boot checks of SSH signatures: /bin/ssh-keygen, and signed
 * commits and tags in /bin/git (docs/signing.md).
 *
 * The fixtures in /apps/tests/share/sshsig were made on the build machine
 * by OpenSSH's ssh-keygen and git: a key, a signature of message.txt, and
 * (expected.txt) the ids of the signed commit and tag that git 2.34+
 * makes for this test's repository with that key. Ed25519 signatures are
 * deterministic, so ours must match byte for byte, and so the ids too.
 * Each command runs with stdin and stdout on files (posix_spawn file
 * actions). Prints PASS/FAIL lines.
 */
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define FIX "/apps/tests/share/sshsig"

static int failures;
static char out_path[96], dir[64];
static char out[8192];                  /* the last command's output */

static void check(int ok, const char *what)
{
    printf("sshsigtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("sshsigtest:   the output was: \"%s\"\n", out);
        failures++;
    }
}

/* Run prog with args (NULL-terminated; args[0] is the name), stdin from
   in (or none), stdout and stderr into out[]. Returns the exit code. */
static int run(const char *prog, const char *in, char *const args[])
{
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (in)
        posix_spawn_file_actions_addopen(&fa, 0, in, O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid;
    int st = -1;
    if (posix_spawn(&pid, prog, &fa, NULL, args, environ) != 0 || waitpid(pid, &st, 0) < 0)
        st = -1;
    posix_spawn_file_actions_destroy(&fa);
    out[0] = 0;
    FILE *f = fopen(out_path, "r");
    if (f) {
        size_t len = fread(out, 1, sizeof out - 1, f);
        out[len] = 0;
        fclose(f);
    }
    return st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

#define KEYGEN(in, ...) run("/bin/ssh-keygen", in, (char *const[]){ "ssh-keygen", __VA_ARGS__, NULL })
#define GIT(...) run("/bin/git", NULL, (char *const[]){ "git", "-C", dir, __VA_ARGS__, NULL })

static char *slurp(const char *path)
{
    static char buf[4][4096];
    static int which;
    char *b = buf[which++ & 3];
    b[0] = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        b[fread(b, 1, 4095, f)] = 0;
        fclose(f);
    }
    return b;
}

/* A line of expected.txt: "commit <hex>", "tag <hex>", "fp <line>". */
static void expected(const char *key, char *val, size_t cap)
{
    const char *s = slurp(FIX "/expected.txt");
    size_t kl = strlen(key);
    val[0] = 0;
    for (const char *l = s; *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : l + strlen(l))
        if (!strncmp(l, key, kl) && l[kl] == ' ') {
            snprintf(val, cap, "%.*s", (int)strcspn(l + kl + 1, "\n"), l + kl + 1);
            return;
        }
}

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static void keygen_checks(void)
{
    char fp[160], line[256];
    expected("fp", fp, sizeof fp);
    KEYGEN(NULL, "-l", "-f", FIX "/id_ed25519.pub");
    check(fp[0] && !strncmp(out, fp, strlen(fp)), "ssh-keygen -l: OpenSSH's fingerprint");
    KEYGEN(NULL, "-l", "-f", FIX "/id_ed25519");
    check(fp[0] && !strncmp(out, fp, strlen(fp)), "ssh-keygen -l on the private key: the same");
    KEYGEN(NULL, "-y", "-f", FIX "/id_ed25519");
    check(!strcmp(out, slurp(FIX "/id_ed25519.pub")), "ssh-keygen -y: OpenSSH's .pub line");

    check(KEYGEN(FIX "/message.txt", "-Y", "sign", "-f", FIX "/id_ed25519", "-n", "file") == 0 &&
              !strcmp(out, slurp(FIX "/message.txt.sig")),
          "-Y sign: OpenSSH's signature, byte for byte");
    int r = KEYGEN(FIX "/message.txt", "-Y", "verify", "-f", FIX "/allowed_signers", "-I", "boot@leptos.invalid",
                   "-n", "file", "-s", FIX "/message.txt.sig");
    snprintf(line, sizeof line, "Good \"file\" signature for boot@leptos.invalid with ED25519 key %.50s", fp + 4);
    check(r == 0 && strstr(out, line), "-Y verify: OpenSSH's signature is good, in its words");
    check(KEYGEN(FIX "/allowed_signers", "-Y", "verify", "-f", FIX "/allowed_signers", "-I",
                 "boot@leptos.invalid", "-n", "file", "-s", FIX "/message.txt.sig") == 255 &&
              strstr(out, "Could not verify signature."),
          "-Y verify: other data is refused");
    check(KEYGEN(FIX "/message.txt", "-Y", "verify", "-f", FIX "/allowed_signers", "-I", "boot@leptos.invalid",
                 "-n", "git", "-s", FIX "/message.txt.sig") == 255,
          "-Y verify: the wrong namespace is refused");
    check(KEYGEN(FIX "/message.txt", "-Y", "verify", "-f", FIX "/allowed_other", "-I", "boot@leptos.invalid",
                 "-n", "file", "-s", FIX "/message.txt.sig") == 255,
          "-Y verify: a key not in allowed_signers is refused");
    check(KEYGEN(NULL, "-Y", "find-principals", "-f", FIX "/allowed_signers", "-s", FIX "/message.txt.sig") == 0 &&
              !strcmp(out, "boot@leptos.invalid\n"),
          "-Y find-principals");

    /* A new key: its .pub, and a signature that checks. */
    char key[96], pub[100], msg[96], sig[100];
    snprintf(key, sizeof key, "%s/k", dir);
    snprintf(pub, sizeof pub, "%s.pub", key);
    snprintf(msg, sizeof msg, "%s/msg", dir);
    snprintf(sig, sizeof sig, "%s.sig", msg);
    check(KEYGEN(NULL, "-q", "-t", "ed25519", "-N", "", "-C", "new@leptos", "-f", key) == 0, "ssh-keygen: a new key");
    struct stat st;
    check(stat(key, &st) == 0 && (st.st_mode & 0777) == 0600, "the private key is mode 600");
    char pubtext[256];
    snprintf(pubtext, sizeof pubtext, "%s", slurp(pub));
    KEYGEN(NULL, "-y", "-f", key);
    check(!strncmp(pubtext, "ssh-ed25519 ", 12) && !strcmp(out, pubtext), "-y on it gives its .pub");
    check(KEYGEN(NULL, "-q", "-t", "ed25519", "-N", "", "-f", key) != 0, "an existing key is not overwritten");
    put(msg, "signed here\n");
    KEYGEN(NULL, "-Y", "sign", "-f", key, "-n", "file", msg);
    check(KEYGEN(msg, "-Y", "check-novalidate", "-n", "file", "-s", sig) == 0 && strstr(out, "Good \"file\" signature"),
          "-Y sign then check-novalidate");
}

static void git_checks(void)
{
    char want_commit[64], want_tag[64], line[256], fp[160], a[96];
    expected("commit", want_commit, sizeof want_commit);
    expected("tag", want_tag, sizeof want_tag);
    expected("fp", fp, sizeof fp);
    snprintf(line, sizeof line, "Good \"git\" signature for boot@leptos.invalid with ED25519 key %.50s", fp + 4);

    run("/bin/git", NULL, (char *const[]){ "git", "init", "-q", dir, NULL });
    GIT("config", "user.name", "Boot Test");
    GIT("config", "user.email", "boot@leptos.invalid");
    GIT("config", "gpg.format", "ssh");
    GIT("config", "user.signingkey", FIX "/id_ed25519.pub");    /* the private key beside it signs */
    GIT("config", "gpg.ssh.allowedSignersFile", FIX "/allowed_signers");
    snprintf(a, sizeof a, "%s/a.txt", dir);
    put(a, "signed\n");
    GIT("add", "a.txt");
    setenv("GIT_AUTHOR_DATE", "@1700000000 +0100", 1);
    setenv("GIT_COMMITTER_DATE", "@1700000000 +0100", 1);
    check(GIT("commit", "-q", "-S", "-m", "signed commit") == 0, "git commit -S");
    GIT("log", "-1");
    char want[96];
    snprintf(want, sizeof want, "commit %s", want_commit);
    check(want_commit[0] && strstr(out, want), "the signed commit is git's, byte for byte (same id)");
    check(GIT("verify-commit", "HEAD") == 0 && strstr(out, line), "git verify-commit: good, in git's words");
    GIT("log", "-1", "--show-signature");
    check(strstr(out, line) && strstr(out, "Author: Boot Test"), "git log --show-signature");

    check(GIT("tag", "-s", "v1.0", "-m", "signed tag") == 0, "git tag -s");
    char ref[128];
    snprintf(ref, sizeof ref, "%s/.git/refs/tags/v1.0", dir);
    check(want_tag[0] && !strncmp(slurp(ref), want_tag, strlen(want_tag)), "the signed tag is git's, byte for byte");
    check(GIT("verify-tag", "v1.0") == 0 && strstr(out, line), "git verify-tag: good");
    unsetenv("GIT_AUTHOR_DATE");
    unsetenv("GIT_COMMITTER_DATE");

    GIT("config", "gpg.ssh.allowedSignersFile", FIX "/allowed_other");
    GIT("verify-commit", "HEAD");
    check(strstr(out, "No principal matched.") != NULL, "a key not in allowed_signers: good, but no principal");
    GIT("config", "gpg.ssh.allowedSignersFile", FIX "/allowed_signers");

    GIT("commit", "-q", "--allow-empty", "-m", "not signed");
    check(GIT("verify-commit", "HEAD") == 1 && strstr(out, "no signature found"), "an unsigned commit: no signature");
    GIT("config", "commit.gpgsign", "true");
    GIT("commit", "-q", "--allow-empty", "-m", "signed by config");
    check(GIT("verify-commit", "HEAD") == 0, "commit.gpgsign=true signs");
    check(GIT("commit", "-q", "--allow-empty", "--no-gpg-sign", "-m", "x") == 0 && GIT("verify-commit", "HEAD") == 1,
          "--no-gpg-sign overrides it");
    GIT("config", "gpg.format", "openpgp");
    check(GIT("commit", "-q", "--allow-empty", "-S", "-m", "y") == 128 && strstr(out, "gpg.format"),
          "gpg.format=openpgp: refused, saying why");
}

int main(void)
{
    if (access("/bin/ssh-keygen", X_OK) != 0 || access(FIX "/expected.txt", R_OK) != 0) {
        printf("sshsigtest: SKIP no /bin/ssh-keygen or fixtures\n");
        return 0;
    }
    snprintf(dir, sizeof dir, "/tmp/sshsigtest-%d", (int)getpid());
    snprintf(out_path, sizeof out_path, "/tmp/sshsigtest-%d.out", (int)getpid());
    mkdir(dir, 0700);
    keygen_checks();
    snprintf(dir, sizeof dir, "/tmp/sshsigtest-%d-repo", (int)getpid());
    if (access("/bin/git", X_OK) == 0)
        git_checks();
    unlink(out_path);
    printf("sshsigtest: %s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
