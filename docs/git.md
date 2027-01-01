# git in LeptOS

`/bin/git` is our own small git command, built on libgit2 (the library
that GitHub, Visual Studio and others use to work with repositories). It
reads and writes ordinary git repositories, so a repository made here works
with git anywhere else, and the other way round.

```
           git (src/user/apps/git)       commands, output like git's
              |
           libgit2 (third_party/libgit2)  objects, index, diff, refs, clone
          /    |     \
      miniz  stream.c  POSIX layer        zlib; TLS over lib/tls.c (Mbed TLS);
                |                          files, sockets
              netd
```

## Commands

| Command | |
|---|---|
| `git init [-q] [--bare] [-b branch] [dir]` | A new, empty repository. |
| `git clone [-q] [--bare] [-b branch] [--depth N] [--[no-]single-branch] URL [dir]` | Copy a repository over `https://` (or `http://`). `--depth 1` fetches only the newest commit, which is much less to download. |
| `git config [--global\|--local] name [value]`, `--get`, `--unset`, `-l` | Settings. `--global` is `~/.gitconfig`. Set `user.name` and `user.email` before the first commit. |
| `git status [-s] [-b] [-uno]` | What is staged, what changed and is not staged, what is untracked; the branch and how far it is ahead of or behind its upstream. |
| `git add [-A\|-u] [-v] [-f] path...` | Stage files: copy them into the index (what the next commit will hold). |
| `git rm [--cached] [-r] [-q] path...` | Remove files from the index and the disk (`--cached`: the index only). |
| `git commit [-a] [-q] [--amend] [--allow-empty] [-S \| --no-gpg-sign] -m msg \| -F file` | Record the index as a new commit. Without `-m` an editor opens (`$GIT_EDITOR`, `$EDITOR`, else `/bin/edit`). `-S` signs it (see "Signed commits"). `GIT_AUTHOR_DATE`, `GIT_COMMITTER_NAME` and the like override the configuration, as in git. |
| `git restore [--staged] [--worktree] [--source=rev] path...` | Put files back: the working tree from the index, or (`--staged`) the index from HEAD. |
| `git reset [--soft\|--mixed\|--hard] [rev]`, `git reset [rev] -- path...` | Move the branch to another commit; with paths, unstage them. |
| `git log [--oneline] [--all] [-n N] [-p] [--stat] [--show-signature] [rev \| a..b] [-- path...]` | History, newest first, with the branches and tags at each commit. |
| `git show [--stat] [--show-signature] [obj]` | A commit with its patch, an annotated tag, or a file at a commit (`HEAD~2:README.md`). |
| `git diff [--cached] [--stat] [--name-only] [--exit-code] [a [b]] [-- path...]` | Changes: working tree against the index, the index against HEAD (`--cached`), or between commits. |
| `git branch [-a\|-r] [-v]`, `git branch name [start]`, `-d\|-D`, `-m`, `-u upstream` | List, create, delete (`-d` refuses a branch whose commits would be lost), rename, set the upstream. |
| `git switch branch`, `-c new [start]`, `--detach rev` | Change branches. A name that exists only on the remote (`origin/topic`) becomes a local branch that tracks it. |
| `git checkout branch \| -b new [start] \| rev \| [rev] -- path...` | The older command for both switching and restoring files. |
| `git tag`, `git tag name [rev]`, `git tag -a name -m msg [rev]`, `git tag -s name -m msg [rev]`, `git tag -d name` | List, create (lightweight, annotated, or signed), delete. |
| `git verify-commit [-v] commit...`, `git verify-tag [-v] tag...` | Check signatures (see "Signed commits"). |
| `git remote [-v]`, `add name url`, `remove name`, `rename old new`, `get-url name`, `set-url name url` | The other repositories this one knows by name (`origin` after a clone). |
| `git fetch [-q] [--all] [-p] [--depth N] [remote [refspec...]]` | Download a remote's new commits. Moves the remote-tracking branches (`origin/main`), never your own; `-p` drops those deleted there. |
| `git merge [--ff \| --no-ff \| --ff-only] [-m msg] commit`, `git merge --abort` | Join another branch into this one: a fast-forward if this branch is simply behind, else a merge commit with two parents. On a conflict the files get `<<<<<<<` markers: edit them, `git add` them, `git commit` (`--no-edit` keeps the prepared message). |
| `git pull [-q] [--ff-only \| --no-ff] [remote [branch]]` | `fetch`, then `merge` of the branch's upstream. |
| `git push [-q] [-u] [-f] [--tags] [-d] [remote [src[:dst]...]]` | Send commits and move the remote's branch. Refused if the remote has commits you do not (pull first) unless `-f`. `-u` makes the remote branch the upstream. |
| `git -C dir ...` | Run as if started in `dir`. |

Paths are taken relative to the directory you are in, as in git: in
`src/`, `git add main.c` stages `src/main.c`, and `git status` shows it as
`main.c`. Exit codes are git's: 0 success, 1 "differences" or a refused
action, 128 a fatal error, 129 a usage error.

Colours are used only on a terminal (not in a file, not on the boot
console) and never when `NO_COLOR` is set.

### Passwords

A private repository (or a push) asks for a user name and password on the
terminal; on GitHub the "password" is a personal access token. They can be
stored, in git's own format, in `~/.git-credentials`, one URL per line:

```
https://user:token@github.com
```

The file holds the token in plain text: keep it readable only by you.

### Certificates

`https://` checks the server's certificate as curl does (see
`networking.md`, HTTPS). `GIT_SSL_NO_VERIFY=1` turns the check off.

### Signed commits

Commits and tags are signed with an SSH key, as git 2.34 and later do
(`gpg.format=ssh`); GitHub and GitLab show such commits as "Verified" once
the public key is added to the account as a *signing* key. The settings
are git's:

```
ssh-keygen -t ed25519 -C "you@example.com"        # ~/.ssh/id_ed25519 and .pub
git config --global gpg.format ssh
git config --global user.signingkey ~/.ssh/id_ed25519.pub
git config --global commit.gpgsign true           # sign every commit (or: git commit -S)
git config --global tag.gpgsign true              # and every annotated tag (or: git tag -s)
```

`user.signingkey` may name the private key or its `.pub`; git hands the
`.pub` to ssh-agent, and since LeptOS has no agent, the private key beside
it signs. git here signs in-process (it does not run `ssh-keygen`), with
the same code as `/bin/ssh-keygen`. The key must be Ed25519 and have no
passphrase (`ssh-keygen -p -N "" -f key` removes one). Merge commits are
signed too when `commit.gpgsign` is set; `--no-gpg-sign` skips it once.

Checking needs to know whose keys to trust: an allowed-signers file, in
`ssh-keygen`'s format (one `principal key` line each):

```
git config --global gpg.ssh.allowedSignersFile ~/.ssh/allowed_signers
echo "you@example.com $(cat ~/.ssh/id_ed25519.pub)" >> ~/.ssh/allowed_signers
git verify-commit HEAD
Good "git" signature for you@example.com with ED25519 key SHA256:...
git log --show-signature
```

A good signature from a key not in the file is reported as good, with
"No principal matched.", as git does. `verify-commit` and `verify-tag`
exit 0 only if every commit or tag given is signed and good. Commits
signed here are byte for byte what git with OpenSSH makes (Ed25519
signatures are deterministic), so they check everywhere; OpenPGP (gpg)
and X.509 signatures are neither made nor checked here.

## Limits

- Remotes are `https://` or `http://` URLs, or directories on this machine (`/tmp/project.git`, handy for trying things out). No `ssh://` and no `git://`.
- RatFS file names are at most 123 characters (enough for every file in
  libgit2, Mbed TLS and cJSON; git itself allows up to 4096). A repository
  with longer names cannot be checked out.
- File times are whole seconds. A file changed in the same second as the
  index was written is compared by its content, so `git status` is not
  wrong for it.
- A clone needs room for both the packed history and the checked-out
  files. The drive LeptOS boots from is small: clone large repositories
  with `--depth 1`, to a disk partition.
- No `rebase`, `stash`, `cherry-pick` or submodules.

## Testing

The boot test `gittest` runs `/bin/git` the way a person would (init,
config, add, commit, status, diff, log, branches, switch, rm, restore,
show, and paths typed from a subdirectory), with no network, and checks
its output. A bare repository in `/tmp` plays the server: push, clone, a
fast-forward pull, a refused push, a merge, and a conflict resolved and
committed. The boot test `sshsigtest` signs a commit and a tag and
compares them with what git 2.34 and OpenSSH made for the same repository
on the build machine (the same object ids), then checks `verify-commit`,
`verify-tag`, `log --show-signature`, `commit.gpgsign` and its overrides.
