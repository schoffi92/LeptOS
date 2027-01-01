# Signing and encryption

LeptOS signs and encrypts with public keys the way gpg does, but in three
small open formats, each the one that has become common for its job. So
files signed or encrypted here can be checked or opened with standard
tools elsewhere, and theirs here:

| Job | Format | Tool on LeptOS | The same format elsewhere |
|---|---|---|---|
| Sign and verify files | minisign (Ed25519) | `minisign` | minisign (`-E` keys in minisign 2), its ports |
| Signed packages | a minisign signature of the pack's `SHA256SUMS` | `pkg` | minisign |
| Encryption | age v1 (X25519 or a passphrase) | `age`, `age-keygen` | age, rage |
| Signed git commits and tags | SSH signatures (`gpg.format=ssh`) | `ssh-keygen`, `git` | git with OpenSSH; GitHub and GitLab show them "Verified" |

Status: complete (see "Steps" at the end).

## minisign: signing files

`/bin/minisign` takes minisign's own options, so its documentation
(https://jedisct1.github.io/minisign/) applies. Make a key pair once:

    minisign -G

The secret key goes to `~/.minisign/minisign.key` (another directory with
`$MINISIGN_CONFIG_DIR`, another file with `-s`), protected by a password
you are asked for twice; `-W` makes it without one. The public key goes to
`./minisign.pub` (`-p`): that is the one to hand out. Then:

    minisign -Sm report.pdf                       # writes report.pdf.minisig
    minisign -Sm a.lapp b.lapp -t "release 2027.1"   # several files; a trusted comment
    minisign -Vm report.pdf -p minisign.pub       # check it
    minisign -Vm report.pdf -P RWRFqizApLGN7e...  # the public key given as text

Verifying prints `Signature and comment signature verified` and the
trusted comment, and exits 0; anything else exits 1 with the reason.
`-Q` prints only the trusted comment, `-q` nothing; `-o` copies the file
to the output after checking it (`minisign -Vom x.tar.gz | tar ...`).
`-R` writes the public key again from the secret key; `-C` changes its
password (`-C -W` removes it).

A signature file has four lines:

    untrusted comment: signature from minisign secret key
    RUTPxMKN...                          <- "ED", the key id, the signature
    trusted comment: timestamp:1796762692	file:report.pdf	hashed
    2L5cKhww...                          <- the signature of (signature + trusted comment)

The first comment can be changed by anyone; the trusted comment cannot,
since it is signed too. By default it holds the time and the file's name.
What is signed is the BLAKE2b-512 hash of the file ("ED", "prehashed"),
so a file of any size is read once, in pieces. The older form, "Ed",
signs the file itself and needs it all in memory: `-l` makes one,
verifying accepts both, and `-H` refuses the older form.

### Keys and passwords

The secret key file holds the key id (8 random bytes, printed as 16 hex
digits), the Ed25519 key and a BLAKE2b checksum, XORed with scrypt of the
password; a wrong password shows as a checksum that does not match. The
key also records how much work scrypt is to do (libsodium's `opslimit`
and `memlimit`, which minisign stores), so any minisign can open it.

Here a new key gets scrypt with N=2^16, r=8: 64 MiB of memory and about a
second. minisign elsewhere uses 1 GiB. Both open each other's keys,
provided the memory is there: `minisign` on LeptOS allows up to 256 MiB,
and for a key that needs more it says how much and suggests making the
key elsewhere with less, or without a password (`-W`). Keys from here
work in minisign everywhere.

Passwords are read with `getpass()` (libc, `src/user/posix/getpass.c`):
from the terminal with echo off, or as a line from the input when that
is not a terminal, so a script can pipe one in. git asks for its HTTPS
passwords the same way.

### Compatibility

The code is `src/user/lib/minisig.c` (the formats; plain C with no
library calls, so `pkg` can use it) and `src/user/apps/minisign/`. Not
supported: minisign 2's new default, SLH-DSA (post-quantum keys and
`.minisig2` files); minisign 2 still makes and checks Ed25519 keys with
`-E`, and signs and verifies with them as before.

Signatures from minisign 2.0.1's release are *randomized* (libsodium's
hedged Ed25519); ours are RFC 8032's deterministic ones: the same key,
file and comment give the same bytes. Both kinds are valid, and each side
verifies the other's. Checked on the build machine, against minisign
2.0.1 (unpacked from its release, which we verified with `minisign` here
and jedisct1's public key): it verifies ours, prehashed and legacy, and
we verify its; it opens our password-protected keys (after `-C` too) and
we refuse its 1 GiB ones with the message above; a changed file or
trusted comment is refused by both.

## Signed packages

Every `.lapp` the build makes is signed, and `pkg install` takes only
packs signed by a key the system trusts. Making, replacing and trusting
the keys: `pack_keys.md`.

**What is signed.** A pack is a zip whose entries are stored as they are.
`mkpack` adds two entries at the end:

| Entry | What it holds |
|---|---|
| `SHA256SUMS` | the SHA-256 of every other entry, one line each (as `sha256sum` prints them) |
| `SHA256SUMS.minisig` | a minisign signature of `SHA256SUMS`, trusted comment `leptos-pack <name> <version>` |

So one signature covers every file in the pack. Being minisign's own
format, it can be checked anywhere: unzip a pack, then
`minisign -Vm SHA256SUMS -p build.pub` and `sha256sum -c SHA256SUMS`.

**The key.** The build signs with `PACK_KEY`, by default
`~/.config/leptos/pack.key` on the build machine, outside the repository:
a secret key is never committed. The first build makes it (`packkey`, in
`tools/mkpack/`), with no password, since a build cannot stop to ask for
one. Its public key goes on the drive as `/etc/pkg/keys/build.pub`. Each
build machine has its own key: keep the file to keep making packs that
systems built earlier on that machine accept. `make PACK_KEY=/path/to/key`
uses another (any minisign Ed25519 key without a password).

**What `pkg install` checks**, before anything is copied:

1. the zip index: at most 1024 entries, every name whole and different;
2. every entry against `SHA256SUMS`, and that every entry (but
   `SHA256SUMS` and its signature) is listed there: no file can be added
   to a signed pack;
3. the signature: made by a key in `/etc/pkg/keys`, matching
   `SHA256SUMS`, its trusted comment naming this pack's name and version
   from the manifest (so a signature cannot be moved to another pack).

With `--key <file.pub>`, `pkg install` and `pkg verify` take that one key
in place of those in `/etc/pkg/keys`: a pack signed by any other is not
accepted. The DevKit's Software Center installs so, with the key of the
source a pack came from.

A pack that fails 1 or 2 is refused. A pack that fails 3 (unsigned, a
key not trusted, a signature that does not match) is refused too, unless
root installs it with `pkg install --allow-untrusted <file>`, which warns
and says so again in its last line. The packs that come with the system
are boot modules the build placed (`/proc/boot/<name>.lapp`, listed in the
registry), not installed, so they are not checked at boot. The installer
checks each one it puts on a disk (`pkg verify`, then `pkg install`), so
an installed system's packs are checked like any other.

    pkg verify app.lapp    # what install would check, and who signed it
    pkg keys               # the trusted keys

To trust another signer, root copies their minisign public key into
`/etc/pkg/keys` (any name ending `.pub`); deleting it removes the trust.

pkg says what it does where it was started, and in the system log; its exit
code says why it refused (0 installed, 2 contents do not match
`SHA256SUMS`, 3 not signed, 4 unknown key, 5 bad signature, 6 signed for
another pack, 7 a library it needs is not installed (`manifest.md`,
"Library packs"; for remove: another pack needs its libraries), 8 a
library pack would replace a file it does not own, 1 anything else). The
App Manager shows that reason.

## Signed system patches

System patches (`.lpatch`, `docs/patching.md`) are signed the same way:
`SHA256SUMS` and its minisign signature, trusted comment
`leptos-patch <id> <from> <to>`. They use a key of their own,
`PATCH_KEY` (`~/.config/leptos/patch.key`), made by the first build like
the pack key and never committed. Its public key goes on the drive as
`/etc/patch/keys/build.pub`, which is where patches are trusted from, not
`/etc/pkg/keys`: a key that signs packs cannot sign system changes.

**What `lpatch` checks**, before anything changes: the zip's index and
`mimetype`; every entry against `SHA256SUMS`, with nothing unlisted; the
signature, by a key in `/etc/patch/keys`, matching `SHA256SUMS`, its
trusted comment naming the manifest's id, `from` and `to` (so a signature
cannot be moved to another patch, or another upgrade path). There is no
`--allow-untrusted`: an unsigned patch, an unknown key or a bad signature
is always refused (exit 3, 4, 5; 2 for contents, 6 for a signature made
for another patch). `lpatch info` shows the signer's key id; the System
Update window shows it, and says why a patch is refused.

**Trusting keys.** Root manages them in System Update's Keys tab, or
with `lpatch keys`:

    lpatch keys                       # the trusted keys and their comments
    sudo /sbin/lpatch keys add /home/jack/vendor.pub   # copied in as <key id>.pub
    sudo /sbin/lpatch keys remove <key id or file>

**Keeping the key.** Installed systems take only patches signed with a
key they trust, so the build machine's `patch.key` must outlive them: a
lost key means every installed system has to be told about a new one by
hand (Keys, Add key...). To move to a new key, sign one last patch with
the old key that carries the new public key, as an `/etc` file patches
may carry: `make patch FROM=... PATCH_ALLOW_ETC=/etc/patch/keys/new.pub`
(the new key added to the drive's `/etc` in `mk/drive.mk`, beside
`build.pub`, so that it is in the release). `make PATCH_KEY=<file>`
signs with another key (minisign Ed25519, no password).

## age: encrypting files

`/bin/age` and `/bin/age-keygen` take age's options
(https://age-encryption.org), so its documentation applies:

    age-keygen -o key.txt                    # a key pair; prints "Public key: age1..."
    age -r age1... -o report.pdf.age report.pdf     # encrypt to a public key
    age -R friends.txt -a report.pdf > report.asc   # to several, as text (armor)
    age -d -i key.txt -o report.pdf report.pdf.age  # decrypt
    age -p -o notes.age notes.txt            # with a passphrase instead
    age-keygen -y key.txt                    # the public key of a key file

The key file holds the secret key (`AGE-SECRET-KEY-1...`) with the public
key in a comment; `-o` makes it readable only by you, and never
overwrites a key. Hand out the `age1...` line. A file can be encrypted to
many recipients; each one's key opens it.

How it works: a random 16-byte file key encrypts the data, in 64 KiB
chunks with ChaCha20-Poly1305, each chunk numbered and the last one
marked, so a chunk cannot be changed, moved, dropped or cut off without
decryption failing. The file key is sealed once per recipient, in the
text header: with X25519 and HKDF-SHA-256 for a public key, with scrypt
for a passphrase. An HMAC over the header stops anyone adding or changing
a recipient. `-a` wraps it all in a PEM armor
(`-----BEGIN AGE ENCRYPTED FILE-----`) for mail or chat.

Passphrases go through scrypt. Here `age -p` uses work factor 16 (64 MiB
of memory); age elsewhere uses 18 (256 MiB), and so needs that memory to
decrypt: a LeptOS with 256 MB in all cannot, and says so ("scrypt needs
256 MiB of memory, more than is free"). Files from here open everywhere.
The passphrase is read with `getpass()`, as minisign's are.

### Compatibility

The format code is `src/user/lib/age.c`, checked on the build machine
against age 1.4.0 (its release, checksum verified): each decrypts the
other's files, plain and armored, empty, short, exactly one chunk and
several; two recipients; passphrases both ways (age's own default work
factor too); both refuse a changed chunk, a cut-short file, trailing
data, a changed header, a wrong key or passphrase.

Not supported:
- **post-quantum keys**: age 1.4 makes ML-KEM-768 + X25519 hybrid keys
  (`age1pq1...`, `AGE-SECRET-KEY-PQ-1...`) by default. They need ML-KEM,
  SHA-3 and HPKE, which Monocypher does not have. `age` here says so when
  given one, or a file only such a key opens. age 1.4 still makes and
  uses X25519 keys (`age-keygen -pq=false`), and decrypts files for them.
- SSH keys as recipients or identities, encrypted identity files, plugins.

## SSH keys and signed git commits

`/bin/ssh-keygen` is the part of OpenSSH's that signing needs, for Ed25519
keys, with its options and messages:

    ssh-keygen -t ed25519 -C "you@example.com"   # ~/.ssh/id_ed25519 (mode 600) and .pub
    ssh-keygen -y -f key                         # the public key line of a private key
    ssh-keygen -l -f key.pub                     # 256 SHA256:... comment (ED25519)
    ssh-keygen -Y sign -f key -n file report.pdf # report.pdf.sig
    ssh-keygen -Y verify -f allowed_signers -I you@example.com -n file -s report.pdf.sig < report.pdf
    ssh-keygen -Y check-novalidate -n file -s report.pdf.sig < report.pdf
    ssh-keygen -Y find-principals -f allowed_signers -s report.pdf.sig

The key files are OpenSSH's: a key made here works with `ssh`, git and
GitHub, and one made by OpenSSH works here, if it has no passphrase (an
encrypted key is refused, saying how to remove the passphrase). A
signature (SSHSIG, `-----BEGIN SSH SIGNATURE-----`) is Ed25519 over
SHA-512 of the data, bound to a *namespace* (`-n`: git uses "git"), so a
signature made for one purpose cannot be passed off for another. An
allowed-signers file lists who owns which key (`principal[,principal]
[namespaces="..."] ssh-ed25519 AAAA...`); principals may use `*`, `?`
and `!`. Not supported: other key types (RSA, ECDSA, security keys),
certificates, an agent, and the rest of ssh-keygen.

git signs commits and tags with it: `git commit -S`, `git tag -s`,
`commit.gpgsign`, `git verify-commit`, `git log --show-signature`; see
`git.md`, "Signed commits".

### Compatibility

The format code is `src/user/lib/sshsig.c`, checked on the build machine
against OpenSSH 8.2's ssh-keygen: our signatures are byte for byte its own
(empty, short and 100 KB files, and a commit as git signs it), each
verifies the other's, the same words for verify, check-novalidate and
find-principals; each reads the other's key files and fingerprints;
`namespaces=`, wildcard and negated principals agree.

## The cryptography

All of it is small, plain C that calls nothing from a C library, so the
same code runs in native programs (`pkg`, which has no C library), in
POSIX apps, and on the build machine (`mkpack`, which signs the packs).

**Monocypher 4.0.3** (`third_party/monocypher`, unmodified;
`/lib/libmonocypher.so.4`) does the public-key work:

| What | Used for |
|---|---|
| Ed25519 (RFC 8032), in the optional `monocypher-ed25519.c`, with SHA-512 | minisign signatures, SSH signatures |
| X25519 (RFC 7748) | age: agreeing a key with a recipient's public key |
| BLAKE2b | minisign: the hash of a signed file, the secret key's checksum |
| ChaCha20-Poly1305 (RFC 8439, the IETF form) | age: sealing the file key and every chunk of data |

Monocypher's own "EdDSA" (`crypto_eddsa_*`) is Ed25519 with BLAKE2b in
place of SHA-512: not what minisign or OpenSSH use. Everything here uses
`crypto_ed25519_*`.

**Ours**, in `src/user/lib/`, on the SHA-256 that `/etc/shadow` already
uses (`sha256.c`, with PBKDF2):

| File | What | Used for |
|---|---|---|
| `kdf.c` | HMAC-SHA-256 (RFC 2104), HKDF-SHA-256 (RFC 5869), scrypt (RFC 7914) | age's keys and header MAC; scrypt: password-protected minisign keys, age passphrases |
| `base64.c` | base64, strict: one spelling per byte string | every key, signature and armor |
| `bech32.c` | Bech32 (BIP 173) | age's keys: `age1...`, `AGE-SECRET-KEY-1...` |

scrypt is the one with a cost to think about. It is slow on purpose, and
needs `128 * r * N` bytes of memory, so a password guesser cannot run it
cheaply on many chips at once. The caller hands it that memory
(`scrypt_work_size`); `pkg`, which only verifies, never needs it.

For POSIX apps, `src/user/mk/monocypher.mk` builds `libmonocypher.a` (and from it
`/lib/libmonocypher.so`) and `libsign.a` (`sha256.c`, `kdf.c`,
`base64.c`, `bech32.c`, `minisig.c`, the POSIX-only `age.c` and
`sshsig.c`, and `auth.c` and `users.c` for passwords and accounts); an
app names them in its `app.mk`
(`APP_LIBS_<app> := $(MONO_LIB) $(SIGN_LIB)`). Native programs get
Monocypher through `LIB_OBJS`, compiled freestanding. The headers are in
`/usr/include` for TinyCC (`tcc -lmonocypher`).

## Tests

`sshsigtest`, at boot, uses files that OpenSSH's ssh-keygen and git made
on the build machine (`src/packs/tests/sshsig/`; a test key only):
`ssh-keygen -l` and `-y` give OpenSSH's fingerprint and `.pub` line; `-Y
sign` gives OpenSSH's signature byte for byte; `-Y verify` accepts it in
OpenSSH's words and refuses other data, another namespace and a key not
listed; `find-principals`; a new key (mode 600, not overwritten) that
signs and checks. Then git: a commit signed with `commit -S` and a tag
with `tag -s` in a fresh repository (fixed dates) have exactly the object
ids that git 2.34 with OpenSSH gives them; `verify-commit`, `verify-tag`
and `log --show-signature` say "Good"; a key not in the allowed-signers
file, an unsigned commit, `commit.gpgsign`, `--no-gpg-sign`, and
`gpg.format=openpgp` refused.

`agetest`, at boot, uses files that age 1.4.0 made on the build machine
(`src/packs/tests/age/`; a test key only): a message encrypted to a key,
plain and armored; two chunks (70000 bytes of numbered lines, which the
test makes again to compare); passphrase files at work factors 16 and 18
(18 is opened, or refused for its 256 MiB); a file only a post-quantum key
opens (refused, saying why). Then round trips with `/bin/age` and
`/bin/age-keygen`: a new key (and not overwriting it), 200000 bytes to two
recipients, a passphrase with armor; and a changed byte refused.

`pkgsigtest`, at boot, runs `pkg` as a person would: `pkg keys` and
`pkg verify` on the build-signed `/hello.lapp`; it refuses a pack with no
signature, one signed by a key not in `/etc/pkg/keys`, one with an entry
left out of `SHA256SUMS` (its signature good), one with a byte of its
manifest changed, and one with that change also written into
`SHA256SUMS` (only the signature catches it); `--allow-untrusted`
installs the unsigned one. The refused packs are made by the build
(`mkpack --test-unlisted`, a second key) or by the test itself. On the
build machine, minisign 2.0.1 verifies the packs' signatures.

`minisigntest`, at boot, uses files that minisign 2.0.1 made on the build
machine (`src/packs/tests/minisign/`; test keys only: `ref.key` has no
password, `enc.key`'s is "leptos"): it verifies minisign's signatures,
prehashed and legacy, and refuses them with a changed file, a changed
trusted comment, another key, or (legacy) under `-H`; signs with
minisign's key and compares, byte for byte, with what Python's RFC 8032
Ed25519 made; opens our encrypted key (which minisign then signed with)
and refuses a wrong password; and runs `/bin/minisign` the way a person
would: `-G` with a password, `-S`, `-V`, `-C`, `-R`.

`cryptotest`, at boot, checks each piece against published vectors (the
expected values also computed with OpenSSL and libsodium on the build
machine): Ed25519 (RFC 8032 tests 1-3, and a changed message or signature
refused), SHA-512, BLAKE2b (RFC 7693), X25519 (RFC 7748), ChaCha20-Poly1305
(RFC 8439, and a changed byte refused), HMAC-SHA-256 (RFC 4231 tests 1, 2,
6), HKDF (RFC 5869 tests 1, 3), PBKDF2, scrypt (RFC 7914: N=16, and N=1024
with r=8, p=16: 1 MiB of memory), base64 (RFC 4648, and malformed text
refused) and Bech32 (BIP 173's valid and invalid strings, age's key texts).

## Steps

1. The cryptography and its tests. **Done.**
2. `minisign`: keys, signing, verifying. **Done.**
3. Signed packages: `mkpack` signs, `pkg` checks. **Done.**
4. `age` and `age-keygen`. **Done.**
5. `ssh-keygen` (the parts git needs) and signed git commits and tags. **Done.**
