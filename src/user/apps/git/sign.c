/*
 * git - signed commits and tags, with SSH keys (gpg.format=ssh), as git
 * 2.34+ makes and checks them; GitHub and GitLab show them as verified.
 *
 * Signing: the commit (or tag) is made as text, signed in-process with
 * lib/sshsig.c (namespace "git"), and stored with the signature: in a
 * commit's "gpgsig" header, after a tag's message. The key is
 * user.signingkey: a private key file, or its .pub beside it (git hands a
 * .pub to ssh-agent; there is no agent here, so the private key next to it
 * is used).
 *
 * Checking: the signature against the signed text, then who it is from in
 * gpg.ssh.allowedSignersFile (ssh-keygen's ALLOWED SIGNERS format), printed
 * as git prints ssh-keygen's words:
 *   Good "git" signature for alice@example.com with ED25519 key SHA256:...
 * A good signature from a key not listed is still good, but says so
 * ("No principal matched."), as git does. OpenPGP and X.509 signatures
 * are not checked here.
 */
#include "git.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <monocypher.h>
#include "sshsig.h"

/* ---- configuration ---- */

static int config_bool(git_repository *repo, const char *name, int dflt)
{
    git_config *cfg;
    int v = dflt;
    if (git_repository_config_snapshot(&cfg, repo) == 0) {
        if (git_config_get_bool(&v, cfg, name) != 0)
            v = dflt;
        git_config_free(cfg);
    }
    return v;
}

/* A config string, malloc'd, or NULL. */
static char *config_string(git_repository *repo, const char *name)
{
    git_config *cfg;
    git_buf b = { 0 };
    char *v = NULL;
    if (git_repository_config_snapshot(&cfg, repo) == 0) {
        if (git_config_get_string_buf(&b, cfg, name) == 0)
            v = strdup(b.ptr);
        git_buf_dispose(&b);
        git_config_free(cfg);
    }
    return v;
}

/* "~/x" -> "$HOME/x"; malloc'd. */
static char *expand_home(const char *path)
{
    const char *home = getenv("HOME");
    char *out = malloc(strlen(path) + (home ? strlen(home) : 0) + 2);
    if (path[0] == '~' && (path[1] == '/' || !path[1]) && home)
        sprintf(out, "%s%s", home, path + 1);
    else
        strcpy(out, path);
    return out;
}

int sign_wanted(git_repository *repo, int flag, const char *config)
{
    return flag >= 0 ? flag : config_bool(repo, config, 0);
}

static void require_ssh_format(git_repository *repo)
{
    char *fmt = config_string(repo, "gpg.format");
    if (!fmt || strcmp(fmt, "ssh") != 0)
        die("signing needs SSH keys here: gpg.format is %s%s%s; set it with\n"
            "  git config --global gpg.format ssh",
            fmt ? "\"" : "not set (OpenPGP, which is not supported)", fmt ? fmt : "", fmt ? "\"" : "");
    free(fmt);
}

static char *read_text(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t cap = 4096, n = 0, r;
    char *b = malloc(cap + 1);
    while ((r = fread(b + n, 1, cap - n, f)) > 0)
        if ((n += r) == cap)
            b = realloc(b, (cap *= 2) + 1);
    fclose(f);
    b[n] = 0;
    *len = n;
    return b;
}

/* The signing key: key (from -S<key> / -u <key>) or user.signingkey. */
static void load_signing_key(git_repository *repo, const char *key, struct ssh_key *k)
{
    require_ssh_format(repo);
    char *conf = key ? NULL : config_string(repo, "user.signingkey");
    const char *v = key ? key : conf;
    if (!v)
        die("user.signingkey needs to be set for ssh signing, e.g.\n"
            "  git config --global user.signingkey ~/.ssh/id_ed25519.pub");
    if (!strncmp(v, "key::", 5) || !strncmp(v, "ssh-", 4))
        die("user.signingkey is a public key, which needs ssh-agent to sign with; there is no agent here.\n"
            "Set it to the key file instead: git config --global user.signingkey ~/.ssh/id_ed25519.pub");
    char *path = expand_home(v);
    size_t pl = strlen(path);
    if (pl > 4 && !strcmp(path + pl - 4, ".pub"))
        path[pl - 4] = 0;               /* the private key beside it */
    size_t len;
    char err[SSHSIG_ERR_MAX];
    char *text = read_text(path, &len);
    if (!text)
        die("cannot read the signing key %s: %s", path, strerror(errno));
    if (ssh_parse_private(text, len, k, err) != 0)
        die("the signing key %s: %s", path, err);
    crypto_wipe(text, len);
    free(text);
    free(path);
    free(conf);
}

/* ---- signing ---- */

static char *sign_text(git_repository *repo, const char *key, const char *text, size_t len)
{
    struct ssh_key k;
    load_signing_key(repo, key, &k);
    char *sig = sshsig_sign(&k, "git", text, len);
    crypto_wipe(&k, sizeof k);
    if (!sig)
        die("signing failed");
    return sig;
}

/* Point HEAD's branch (or a detached HEAD) at id, with a reflog line. */
static void move_head(git_repository *repo, const git_oid *id, const char *reflog)
{
    git_reference *head, *r;
    check(git_reference_lookup(&head, repo, "HEAD"), "HEAD");
    const char *name = git_reference_type(head) == GIT_REFERENCE_SYMBOLIC ? git_reference_symbolic_target(head)
                                                                          : "HEAD";
    check(git_reference_create(&r, repo, name, id, 1, reflog), "updating HEAD");
    git_reference_free(r);
    git_reference_free(head);
}

void signed_commit(git_oid *id, git_repository *repo, const char *key, const git_signature *author,
                   const git_signature *committer, const char *message, const git_tree *tree, size_t n,
                   const git_commit **parents, const char *kind)
{
    git_buf buf = { 0 };
    check(git_commit_create_buffer(&buf, repo, author, committer, NULL, message, tree, n, parents), "commit");
    char *sig = sign_text(repo, key, buf.ptr, buf.size);
    size_t sl = strlen(sig);
    while (sl && sig[sl - 1] == '\n')   /* the header holds it without the last newline, as git */
        sig[--sl] = 0;
    check(git_commit_create_with_signature(id, repo, buf.ptr, sig, "gpgsig"), "signed commit");
    /* The reflog line, as git writes it: "commit (amend): <subject>". */
    char reflog[200];
    size_t sn = strcspn(message, "\n");
    snprintf(reflog, sizeof reflog, "commit%s: %.*s", kind, (int)(sn > 150 ? 150 : sn), message);
    move_head(repo, id, reflog);
    free(sig);
    git_buf_dispose(&buf);
}

void signed_tag(git_oid *id, git_repository *repo, const char *key, const char *name, const git_object *target,
                const git_signature *tagger, const char *message, int force)
{
    char hex[GIT_OID_HEXSZ + 1];
    git_oid_tostr(hex, sizeof hex, git_object_id(target));
    int off = tagger->when.offset, a = off < 0 ? -off : off;
    size_t cap = strlen(message) + strlen(name) + strlen(tagger->name) + strlen(tagger->email) + 256;
    char *text = malloc(cap);
    int n = snprintf(text, cap, "object %s\ntype %s\ntag %s\ntagger %s <%s> %lld %c%02d%02d\n\n%s", hex,
                     git_object_type2string(git_object_type(target)), name, tagger->name, tagger->email,
                     (long long)tagger->when.time, off < 0 ? '-' : '+', a / 60, a % 60, message);
    char *sig = sign_text(repo, key, text, (size_t)n);
    char *all = malloc((size_t)n + strlen(sig) + 1);
    sprintf(all, "%s%s", text, sig);
    int e = git_tag_create_from_buffer(id, repo, all, force);
    if (e == GIT_EEXISTS)
        die("tag '%s' already exists", name);
    check(e, "signed tag");
    free(all);
    free(sig);
    free(text);
}

/* ---- checking ---- */

/* Check sig over data, printing git's lines to out. 0 good, 1 not. */
static int check_sig(git_repository *repo, const char *sig, size_t sl, const char *data, size_t dl, FILE *out)
{
    if (strstr(sig, "-----BEGIN PGP SIGNATURE-----") || strstr(sig, "-----BEGIN SIGNED MESSAGE-----")) {
        fprintf(out, "an OpenPGP or X.509 signature: not checked here (only SSH signatures)\n");
        return 1;
    }
    uint8_t pk[32];
    char err[SSHSIG_ERR_MAX], fp[64];
    if (sshsig_verify(sig, sl, "git", data, dl, pk, err) != 0) {
        fprintf(out, "%s\nCould not verify signature.\n", err);
        return 1;
    }
    ssh_fingerprint(pk, fp);
    char *conf = config_string(repo, "gpg.ssh.allowedSignersFile");
    if (!conf) {
        fprintf(out, "error: gpg.ssh.allowedSignersFile needs to be configured and exist for ssh signature "
                     "verification\n");
        return 1;
    }
    char *path = expand_home(conf);
    char principals[2048];
    int found = ssh_allowed_principals(path, pk, "git", principals, sizeof principals);
    if (found < 0) {
        fprintf(out, "error: gpg.ssh.allowedSignersFile needs to be configured and exist for ssh signature "
                     "verification (%s: %s)\n", path, strerror(errno));
        free(path);
        free(conf);
        return 1;
    }
    if (found > 0)
        fprintf(out, "Good \"git\" signature for %s with ED25519 key %s\n", strtok(principals, ","), fp);
    else
        fprintf(out, "Good \"git\" signature with ED25519 key %s\nNo principal matched.\n", fp);
    free(path);
    free(conf);
    return 0;
}

/* -1: not signed; else as check_sig. */
int verify_commit_signature(git_repository *repo, const git_oid *id, FILE *out)
{
    git_buf sig = { 0 }, data = { 0 };
    if (git_commit_extract_signature(&sig, &data, repo, (git_oid *)id, NULL) != 0)
        return -1;
    int r = check_sig(repo, sig.ptr, sig.size, data.ptr, data.size, out);
    git_buf_dispose(&sig);
    git_buf_dispose(&data);
    return r;
}

/* A tag's signature: after its message, from the last line that begins one. */
static int verify_tag_object(git_repository *repo, const git_oid *id, FILE *out)
{
    git_odb *odb;
    git_odb_object *o;
    check(git_repository_odb(&odb, repo), "odb");
    check(git_odb_read(&o, odb, id), "tag");
    const char *raw = git_odb_object_data(o);
    size_t n = git_odb_object_size(o);
    static const char begin[] = "-----BEGIN SSH SIGNATURE-----";
    static const char pgp[] = "-----BEGIN PGP SIGNATURE-----";
    const char *s = NULL;
    for (size_t i = 0; i + sizeof begin - 1 <= n; i++)
        if ((i == 0 || raw[i - 1] == '\n') &&
            (!memcmp(raw + i, begin, sizeof begin - 1) || !memcmp(raw + i, pgp, sizeof pgp - 1)))
            s = raw + i;
    int r = -1;
    if (s) {
        char *sig = strndup(s, n - (size_t)(s - raw));
        r = check_sig(repo, sig, strlen(sig), raw, (size_t)(s - raw), out);
        free(sig);
    }
    git_odb_object_free(o);
    git_odb_free(odb);
    return r;
}

/* git verify-commit [-v] <commit>...: 0 if every one is signed and good. */
int cmd_verify_commit(int argc, char **argv)
{
    int verbose = 0, bad = 0, any = 0;
    git_repository *repo = open_repo();
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) {
            verbose = 1;
            continue;
        }
        any = 1;
        git_commit *c = rev_commit(repo, argv[i]);
        if (verbose)
            fprintf(stderr, "%s\n%s", git_commit_raw_header(c), git_commit_message(c));
        int r = verify_commit_signature(repo, git_commit_id(c), stderr);
        if (r < 0)
            fprintf(stderr, "error: %s: no signature found\n", argv[i]);
        bad |= r != 0;
        git_commit_free(c);
    }
    if (!any) {
        fprintf(stderr, "usage: git verify-commit [-v] <commit>...\n");
        return 129;
    }
    git_repository_free(repo);
    return bad;
}

/* git verify-tag [-v] <tag>... */
int cmd_verify_tag(int argc, char **argv)
{
    int verbose = 0, bad = 0, any = 0;
    git_repository *repo = open_repo();
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) {
            verbose = 1;
            continue;
        }
        any = 1;
        git_object *o = rev_object(repo, argv[i]);
        if (git_object_type(o) != GIT_OBJECT_TAG) {
            /* "v1.0" names the tag object when it is annotated. */
            git_reference *ref;
            char full[300];
            snprintf(full, sizeof full, "refs/tags/%s", argv[i]);
            git_object_free(o);
            o = NULL;
            if (git_reference_lookup(&ref, repo, full) == 0) {
                git_object_lookup(&o, repo, git_reference_target(ref), GIT_OBJECT_ANY);
                git_reference_free(ref);
            }
            if (!o || git_object_type(o) != GIT_OBJECT_TAG) {
                fprintf(stderr, "error: %s: cannot verify a non-tag object of type %s.\n", argv[i],
                        o ? git_object_type2string(git_object_type(o)) : "commit");
                bad = 1;
                git_object_free(o);
                continue;
            }
        }
        if (verbose) {
            git_tag *t = (git_tag *)o;
            fprintf(stderr, "tag %s\n%s", git_tag_name(t), git_tag_message(t) ? git_tag_message(t) : "");
        }
        int r = verify_tag_object(repo, git_object_id(o), stderr);
        if (r < 0)
            fprintf(stderr, "error: no signature found\n");
        bad |= r != 0;
        git_object_free(o);
    }
    if (!any) {
        fprintf(stderr, "usage: git verify-tag [-v] <tag>...\n");
        return 129;
    }
    git_repository_free(repo);
    return bad;
}
