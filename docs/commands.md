# Commands

The programs in `/bin` that a shell user types, with their options. They
behave as their GNU and BSD namesakes do where they have the same option,
and their output is the same, so scripts and habits carry over; what
differs is said under each. The shell itself, its built-ins and its
language are in `docs/shell.md`; `docs/commandline.md` lists every command
by what it is for.

Each program prints its usage when an option is wrong. A name `-` is
standard input (or output) wherever a file is read (or written). The
exit status is 0 for success, 1 for "no" or a failure, 2 for a usage
mistake or trouble, unless the tool says otherwise.

The text tools (`grep`, `sed`, `sort`, ...) and the file tools (`find`,
`diff`, `tar`, ...) were checked on the build machine against GNU's,
case by case. `shtest` runs each of them at every boot.

## Files and directories

### ls

```
ls [-1aAdlhRrStFC] [path...]
```

| Option | Does |
|---|---|
| `-l` | long form: mode, owner, group, size, the date of the last change (nothing where it is not known: a file from before RatFS kept times), name |
| `-h` | with `-l`: sizes as `1.5K`, `20M` |
| `-a` / `-A` | also names that start with a dot (`-A`: without `.` and `..`) |
| `-d` | a directory itself, not what is in it |
| `-R` | the directories inside too |
| `-1` | one name per line (`-C`, columns, is accepted: they are the default at a terminal) |
| `-S` / `-t` / `-r` | biggest first / newest first / the order reversed |
| `-F` | a `/` after directories, `@` after links, `*` after programs |

Names are sorted. At a terminal they come in columns with a `/` after
directories; into a pipe or a file, one per line, unmarked. Files named
on the command line come first, then each directory, under a `name:`
line when there is more than one thing to show.

### cat, echo, touch

```
cat [file...]       the files (or standard input) one after another; not a file into itself
echo [-n] args      the arguments and a newline (-n: none); no escapes: printf has them
touch file...       changed now; made if it is not there
touch [-acm] [-r file | -d date | -t [[CC]YY]MMDDhhmm[.ss]] file...
```

`-r` takes another file's time; `-d` takes `2027-01-31`,
`2027-01-31 14:05[:30]` (local time) or `@seconds` since 1970. `-c` makes
no files; `-m` and `-a` set only the modification or the access time
(RatFS and FAT keep only the first).

### cp, mv, rm, mkdir, rmdir, mkfifo, ln

```
cp a b              copy a onto b           cp a b c dir/    into dir
cp -r src dst       a directory tree        cp -p ...       keep modes, times, owners
cp -a src dst       both                    cp -f ...       a target that cannot be written is removed first
mv old new          rename (atomic)         mv a b c dir/    into dir
rm file...          remove                  rm -r dir        a directory and all in it
rm -f ...           no complaint about what is not there
mkdir dir...        mkdir -p a/b/c          with its parents; no complaint if it is there
                    mkdir -m 700 dir        with that mode
rmdir dir...        empty directories only
mkfifo name...      named pipes (FIFOs)     mkfifo -m 600 p  with that mode
ln -s target name   a symbolic link (the target is kept as written); -sf replaces name
```

With `-r`, `cp` copies a symbolic link as a link and a FIFO as a FIFO;
without it, the file the link leads to. A file is not copied onto itself,
nor a directory into itself. `rm` says what it cannot remove and goes on
with the rest; `.`, `..` and `/` it refuses. After `--`, a name may begin
with a `-` (`rm -- -x`).

`ln` makes symbolic links only; RatFS has no hard links. `mv` renames
within one volume. To another volume it copies (modes, times and, for
root, owners too), and removes the old one only when all of it is there.

### install

```
install [-m MODE] [-o USER] [-g GROUP] file dest
install [options] file... dir       install [options] -t dir file...
install -d [options] dir...         make directories, with their parents
```

Copies files into place with a mode (0755 without `-m`; octal, or as
`chmod`'s) and, for root, an owner: what makefiles' `make install` runs.

| Option | Does |
|---|---|
| `-D` | make dest's directories first |
| `-C` | leave a file that is the same already |
| `-T` | dest is a file, not a directory to put things in |
| `-v` | name each thing done |
| `-s`, `-c`, `-p` | accepted, and do nothing (there is no `strip` here) |

A file is written beside the old one and renamed over it, so a program
that is running can be replaced.

### chmod, chown

```
chmod 644 file...         an octal mode (a fourth digit first: 4 setuid, 2 setgid, 1 sticky)
chmod +x script           symbolic: who [ugoa], then + - or =, then the bits [rwxXst]
chmod u+rw,go-w file      clauses joined by commas; u g o after the sign copy that class
chmod -R a+rX dir         the directory and everything under it
chown jack file           chown jack:users file      chown :users file
```

Without u, g, o or a, a symbolic mode is for all, less the umask's bits.
`X` is x only for directories and files that some x is set on. Only the
owner (or root) may change a mode; only root may give a file away; a
user may set a file's group to one they are in.

### stat

```
stat path...               all of it, a few lines each
stat -c FORMAT path...     what FORMAT asks, a line each
stat -L ...                a link's target, not the link
```

| In FORMAT | Is |
|---|---|
| `%n` `%s` `%F` | name, size, type (`regular file`, `directory`, `symbolic link`, ...) |
| `%a` `%A` | mode in octal / as `-rw-r--r--` |
| `%u` `%U` `%g` `%G` | owner and group, number and name |
| `%i` `%h` `%b` | inode, links, blocks |
| `%Y` `%y` / `%X` `%x` | last change / last read: seconds, date (0: not known; RatFS and FAT keep only the last change, and give it for both) |
| `%%` | a percent sign |

### find

```
find [path...] [expression]
```

Walks the trees (the current directory without a path) and does the
expression for each thing it finds; without an action, `-print` for those
it is true of. Links are not followed (but see `-follow`).

| Test | True when |
|---|---|
| `-name PAT`, `-iname PAT` | the last part of the path matches (`* ? [...]`; `-i`: any case) |
| `-path PAT`, `-ipath PAT` | the whole path matches (`-wholename` too) |
| `-type c` | `f` file, `d` directory, `l` link, `c b p s` |
| `-size [+-]N[ckMG]` | the size in 512-byte blocks, or bytes, KiB, MiB, GiB; `+` more, `-` less |
| `-empty` | an empty file or directory |
| `-user NAME`, `-group NAME` | the owner, the group (a name or a number) |
| `-perm MODE`, `-perm -MODE`, `-perm /MODE` | exactly MODE / all its bits / any of them (octal) |
| `-newer FILE`, `-mtime [+-]N` | changed after FILE / N days ago (a time not known counts as 1970) |
| `-true`, `-false` | always, never |

| Action | Does |
|---|---|
| `-print`, `-print0` | the path and a newline / a NUL (for `xargs -0`) |
| `-exec cmd {} ;` | cmd for each (`{}` is the path); true if it succeeds. Quote the `;` in the shell |
| `-exec cmd {} +` | cmd with as many paths at once as fit |
| `-delete` | remove it (and works from the bottom up) |
| `-prune` | do not go into this directory (refused together with `-delete`, which would not keep to it) |

Options: `-maxdepth N`, `-mindepth N`, `-depth` (a directory after what
is in it), `-xdev` (`-mount`: stay on the volume), `-follow` (go where
links lead, but not back into a directory it is in). Operators: `( expr )`, `! expr` (`-not`), `expr -a expr` (or
just two side by side), `expr -o expr`.

```
find . -name '*.c' -newer Makefile
find /tmp -type f -size +1M -exec ls -l {} +
find src -name .git -prune -o -type f -print | xargs grep -l TODO
```

### du, df

```
du [-sahc] [-d N] [path...]    the space taken, in KiB
df [-h] [path...]              how full each filesystem is
```

| `du` option | Does |
|---|---|
| `-s` | only each path's total |
| `-a` | files too, not only directories |
| `-h` | sizes as `1.5M` |
| `-c` | a grand total at the end |
| `-d N` | only directories N levels down or less |

`du` counts the blocks a file holds where the filesystem says (ext2),
else its size rounded up to KiB; a hard-linked file counts once. `df`
shows each mounted filesystem that has a size (its server, size, used,
free, how full, where); `/dev` and `/proc` have none and come only when
named. With a path: the filesystem that path is on.

## Reading and comparing

### less

```
less [file...]          cmd | less
```

| Keys | Do |
|---|---|
| Space, f, PgDn | a page on |
| b, PgUp | a page back |
| Enter, j, Down / k, Up | a line on / back |
| d / u | half a page on / back |
| g, Home / G, End | the start / the end |
| `/re`, `?re` | search forward / back (an extended regular expression; matches are shown in reverse) |
| n / N | the next / the previous match |
| h | the keys, in short |
| q, Ctrl-C | leave |

Long lines wrap; control characters show as `^X`. Text shorter than the
window is printed and `less` ends; into a pipe it is `cat`. The keys come
from the terminal even when the text comes from a pipe.

### diff

```
diff [-u | -U N] [-q] [-r] [-N] [-i] [-b] [-w] a b
```

| Option | Does |
|---|---|
| (none) | the classic form: `3c3`, `< old`, `---`, `> new` |
| `-u`, `-U N` | unified, with 3 (N) lines around each change: what `patch` and git read |
| `-q` | only whether they differ |
| `-r` | directories: the files in both, in subdirectories too; `Only in` for the rest |
| `-N` | with `-r`: a file missing on one side is taken as empty |
| `-i` / `-b` / `-w` | case / the amount of blanks / blanks at all do not matter |

A file against a directory: the file of that name in the directory.
With `-N`, a missing file is dated 1970-01-01 in the headers, by which
`patch` knows to make or remove it. Binary files are only said to differ. Exit status: 0 the same, 1
different, 2 trouble. The edit script is the shortest (Myers's
algorithm, in linear space).

### patch

```
patch -p1 < fix.patch             apply it, names without their first part
patch [options] [file [patchfile]]
```

| Option | Does |
|---|---|
| `-pN` | take N leading parts off the names in the patch (without it: all but the last) |
| `-i F` / `-d DIR` | the patch from F / go to DIR first |
| `-R` | undo the patch |
| `-N` | say nothing of undoing one that is applied already: skip it |
| `-F N` | at most N lines of context may differ (2) |
| `-l` | blanks may differ |
| `-b`, `-z SUF` | keep each file as it was, as `file.orig` (or `fileSUF`) |
| `-o F` / `-r F` | the result / the rejected hunks into F |
| `-E` | remove files that become empty |
| `-s` / `--dry-run` | say only what goes wrong / only say what would happen |
| `-f` / `-t` | do not look whether it is applied already / undo it if it is |

It reads unified diffs (`diff -u`, git), with git's new, deleted and
renamed files and the x bit; not context diffs, git's binary patches or
symbolic links. A hunk is looked for where the patch says, then further
away, then with less of its context, by GNU patch's rules: they were
compared on thousands of random patches. The one difference left: lines
added after a last line without a newline start a line of their own.
Hunks that fit nowhere go to `file.rej`, and the file as it was to
`file.orig`. It never asks: a patch that is applied already is skipped.
Names that are absolute or have `..` in them are refused, and files that
are links. Exit status: 0 all applied, 1 some was not, 2 trouble.

### cmp

```
cmp a b         where they first differ: "a b differ: char N, line L"
cmp -s a b      nothing printed: the status says it
cmp -l a b      every difference: the position and both bytes, in octal
```

Exit status: 0 the same, 1 different, 2 trouble.

## Text

### grep

```
grep [-EFivnclLoqwxhHrs] [-e pattern]... [pattern] [file...]
```

| Option | Does |
|---|---|
| `-E` | extended regular expressions (`\| + ? {} ()` without backslashes) |
| `-F` | the patterns are plain strings |
| `-e pattern` | a pattern (several: any of them; a pattern of several lines: each line) |
| `-i` / `-v` | case does not matter / the lines that do not match |
| `-n` / `-c` | line numbers / only a count per file |
| `-l` / `-L` | only the names of the files with / without a match |
| `-o` | only the matching parts, one per line |
| `-q` | nothing printed: the status says it |
| `-w` / `-x` | whole words / whole lines only |
| `-h` / `-H` | never / always the file name before a line |
| `-r` | through directories (the current one without a file); sorted; links, devices and FIFOs in them are left out |
| `-s` | no messages about files that cannot be read |

Exit status: 0 a line was selected, 1 none, 2 an error.

In the expressions of `grep`, `sed` and `less`, `\w` `\W` are a word's
character and any other, `\s` `\S` a blank and any other, `\<` `\>` `\b`
the ends of a word, and `\t` a tab. In a basic expression (without `-E`)
`\+`, `\?` and `\|` work too. Back-references (`\1`) work only in basic
expressions, and not together with `\|`; `\B` is not here.

### sha256sum

```
sha256sum file...           each file's SHA-256 and name
sha256sum -c list           each file in the list checked: OK or FAILED
```

The list is what `sha256sum` prints. With `-c` the status is 1 if a file
differs or cannot be read; `--quiet` names only those, `--status` prints
nothing.

### sed

```
sed [-nEs] [-i[suffix]] script [file...]
sed [-nEs] [-i[suffix]] -e script... [-f file]... [file...]
```

`-n` prints only what the script prints; `-E` (`-r`) extended regular
expressions; `-i` edits the files in place (keeping a backup with the
suffix, if one is given; if anything goes wrong the file stays as it was); `-s` takes each file on its own.

Addresses: `N`, `$`, `/re/` (`\cREc` with another delimiter, `I` after
it for any case), `first~step`, and a range `a,b` (`b` may be `+N`); `!`
after them for the lines that do not match.

| Command | Does |
|---|---|
| `s/re/repl/flags` | substitute; flags `g`, `p`, `N`, `I`; in repl `&` `\1`..`\9` `\n` `\t`, and `\U` `\L` `\u` `\l` `\E` for the case |
| `y/abc/xyz/` | change characters |
| `d` `D` `p` `P` `n` `N` `=` | delete, print, next line, line number |
| `q [code]` `Q [code]` | quit (Q: without printing) |
| `a text`, `i text`, `c text` | append, insert, change (or `a\` and the text on the next lines) |
| `h` `H` `g` `G` `x` | the hold space |
| `r file` | the file after the line |
| `: label`, `b`, `t`, `T` | labels and branches |
| `{ ... }` | a group |

`w` and `l` are not here.

```
sed -n '/^#/!p' conf               lines that are not comments
sed -i.bak 's/old/new/g' *.txt     in place, with .bak copies
sed '1!G;h;$!d'                    the lines reversed
```

### awk

```
awk [-F sep] [-v var=value] 'program' [file...]
awk [-F sep] [-v var=value] -f progfile... [file...]
```

The One True AWK, by the language's authors (`third_party/awk`): the
language of *The AWK Programming Language*, second edition, with UTF-8
strings and `--csv`. It is not gawk: no `gensub`, `strftime`,
`asort` or `@include`; `length`, `substr`, `index` count characters, and
the order of `for (k in a)` is its own.

```
awk -F: '{ print $1 }' /etc/passwd
ps | awk 'NR > 1 { n[$5]++ } END { for (u in n) print u, n[u] }'
```

### sort, uniq

```
sort [-nrufbs] [-t c] [-k key]... [-o file] [file...]
uniq [-cdui] [-f N] [-s N] [input [output]]
```

| `sort` option | Does |
|---|---|
| `-n` | by the number at the start (of the line or the key) |
| `-r` / `-u` / `-f` | reversed / each equal line once / case does not matter |
| `-b` / `-s` | leading blanks do not count / equal lines keep their order |
| `-t c` | fields are separated by c (else: blanks start a field) |
| `-k F[.C][nrfb][,F[.C][nrfb]]` | by fields F (to the end, or to the second F) |
| `-o file` | the result there (may be one of the inputs; it stays as it was if anything goes wrong) |

| `uniq` option | Does |
|---|---|
| `-c` | each line with how many times it came |
| `-d` / `-u` | only lines that came more than once / once |
| `-i` | case does not matter |
| `-f N` / `-s N` | the first N fields / then N characters do not count |

`uniq` compares neighbours only: `sort | uniq -c` counts them all.

### wc, head, tail

```
wc [-lwcm] [file...]             lines, words, bytes (-m: characters, UTF-8)
head [-n N | -c N | -N] [-qv]    the first 10 lines (-n -N: all but the last N)
tail [-n N | -c N | -N] [-f] [-qv]   the last 10 lines (-n +N: from line N on)
```

`tail -f` waits and prints what is added to the file; Ctrl-C ends it.
With several files, `head` and `tail` put `==> name <==` before each
(`-q` never, `-v` always) and `wc` adds a `total` line.

### cut, tr, tee, nl

```
cut -f list [-d c] [-s] [--output-delimiter=s] [file...]   fields (separated by a tab)
cut -c list [file...]                                      characters (UTF-8)
cut -b list [file...]                                      bytes
tr [-cs] set1 set2     tr -d [-c] set1     tr -s set1     tr -ds set1 set2
tee [-a] [file...]     standard input to standard output and the files (-a: added to)
nl [-b a|t|n] [-n ln|rn|rz] [-w N] [-s sep] [-v N] [-i N] [file...]
```

A `cut` list is `N`, `N-M`, `N-`, `-M`, joined by commas; `-s` leaves
out lines without the separator.

`tr` sets have ranges (`a-z`), escapes (`\n \t \\ \NNN`), classes
(`[:alpha:] [:digit:] [:alnum:] [:upper:] [:lower:] [:space:] [:blank:]
[:punct:] [:print:] [:graph:] [:cntrl:] [:xdigit:]`) and `[c*N]`; `-c`
takes the complement of set1, `-d` deletes, `-s` squeezes runs into one.
It works on bytes, not UTF-8.

`nl` numbers the lines with text (`-b a`: all), right-aligned in 6
columns and followed by a tab.

### xargs

```
xargs [-0rt] [-n N] [-I rep] [-d c] [command [arg...]]
```

The words of standard input (blanks and newlines separate them; quotes
and `\` work) go after the command's own arguments, as many at a time as
fit, and the command runs (`echo` without one). A command line on LeptOS
holds 64 words and, with the environment, 4096 bytes.

| Option | Does |
|---|---|
| `-n N` | at most N words a run |
| `-I rep` | a run for each line (with `-0`, `-d`: each word), put where `rep` is |
| `-0` / `-d c` | words separated by NUL bytes (`find -print0`) / by c; no quoting |
| `-r` | no run at all when there are no words |
| `-t` | each command on standard error before it runs |

Exit status: 123 if a run failed, 124 if one ended with 255, 126 the
command cannot run, 127 not found.

### seq, printf

```
seq [-w] [-s sep] [-f format] [first [step]] last
printf format [arg...]
```

`seq` counts from first (1) by step (1) to last; `-w` pads with zeros,
`-s` puts sep between the numbers, `-f` formats each (`%g`, `%f`, `%e`).

`printf` is the shell's built-in as a program too (for `xargs`, `find
-exec` and `env`). The format's escapes (`\n \t \\ \a \b \f \r \v \NNN
\xHH`) and conversions: `%s`, `%b` (a string with escapes), `%c`, `%d
%i %u %o %x %X` (`'c` gives c's code), `%e %E %f %F %g %G`, `%%`, with
flags `- + space 0 #`, a width and a precision (`*`: from an argument).
Left-over arguments use the format again.

```
printf '%-10s %5d\n' apples 3 pears 12
```

## Archives and compression

### tar

```
tar cf a.tar path...      create            tar czf a.tgz path...   gzip-compressed
tar tvf a.tar             list              tar xf a.tgz [-C dir]   extract (into dir)
tar xf a.tar name...      only those, and what is under them
tar xf a.txz --strip-components=1    without the names' first part
```

| Letter | Does |
|---|---|
| `c` `t` `x` | create, list, extract |
| `f file` | the archive (`-`: standard input or output) |
| `z` / `j` | gzip / bzip2 when creating; gzip, bzip2 and xz archives are recognised when reading, with or without `z`, `j`, `J` (there is no xz compressor) |
| `v` | name each file (`tv`: mode, owner, size, date) |
| `k` | keep files that are there |
| `-O` | extract to standard output |
| `-C dir` | change to dir first |
| `--strip-components=N` | extract without the first N parts of the names |

The letters may come with or without a `-`: `tar -xzvf a.tgz`. Archives
are POSIX ustar, with GNU's records for names and link targets over 100
bytes and for files over 8 GiB; GNU and pax archives are read. Files,
directories and symbolic links (hard links too, when extracting);
owners are kept only by root. A
leading `/` is taken off names, and names with `..` are refused, as are
names that go through a symbolic link the archive itself made: an archive
cannot write outside where it is unpacked. A name asked for that is not in
the archive, or a damaged compressed one, gives status 2. After `--` all
words are names, also those beginning with `-`.

### cpio

```
find dir | cpio -o > a.cpio     the files named on standard input, into an archive
cpio -it < a.cpio               list (-v: mode, owner, size, date)
cpio -id < a.cpio               extract, making the directories needed
cpio -i 'pat*' < a.cpio         only names matching a pattern
```

| Option | Does |
|---|---|
| `-o` / `-i` / `-t` | write, read, list (with `-i`) |
| `-d` | make the directories files need |
| `-u` | replace files that are there (otherwise they are left) |
| `-m` | keep the modification times |
| `-v` | name each file on standard error |

The format is POSIX.1-1990's (`odc`, magic `070707`): files,
directories, symbolic links and FIFOs. Owners are kept only by root. A
leading `/` is taken off names and names with `..` are refused.

### gzip, gunzip, zcat

```
gzip [-cdfkt19l] [file...]    each file becomes file.gz (the original goes)
gunzip [-cfk] file.gz...      each file.gz becomes file
zcat file.gz...               expanded to standard output
```

| Option | Does |
|---|---|
| `-c` | to standard output; the files stay |
| `-d` | expand (`gunzip` is `gzip -d`, `zcat` is `gzip -dc`) |
| `-k` / `-f` | keep the original / replace what is there |
| `-1` ... `-9` | fast ... small (6) |
| `-t` | test: expand, keep nothing |
| `-l` | sizes and ratio of `.gz` files |

Without a file: standard input to standard output (not compressed data
to a terminal). Several `.gz` members one after another are all read.

### bzip2, bunzip2, bzcat, xz, unxz, xzcat

```
bzip2 [-cdfkt1-9] [file...]     each file becomes file.bz2
bunzip2 [-cfk] file.bz2...      and back      bzcat file.bz2...   to standard output
unxz [-cfk] file.xz...          each file.xz becomes file
xzcat file.xz...                to standard output
xz -t file.xz...                test it
```

The options are `gzip`'s (no `-l`). `xz` only expands: use `gzip` or
`bzip2` to compress. Files that need a dictionary over 64 MiB (more than
`xz -9` makes) are refused, and so are filters for processors other than
x86 and ARM64.

### zip, unzip

```
zip [-r] [-q] [-0..-9] archive.zip path...
unzip [-l | -t | -p] [-d dir] [-o | -n] [-q] archive.zip [name...]
```

`zip -r` takes directories with what is in them; `-0` stores, `-9` packs
smallest. Each file is deflated, or stored when that is not smaller. A
new archive replaces an existing one (no adding to it), and never packs
itself.

| `unzip` option | Does |
|---|---|
| (none) | unpack all, or the names given (`* ? [...]` work) |
| `-l` / `-t` | list (size, date, name) / test each file's CRC |
| `-p` | to standard output |
| `-d dir` | unpack there |
| `-o` / `-n` | replace files without asking / never replace |
| `-q` | quiet |

Without `-o` or `-n`, an existing file is kept and reported (status 1).
Stored and deflated members; no zip64 (4 GiB at most) and no
encryption. As with `tar`, nothing is written outside where it is
unpacked. A name asked for that is not in the archive gives status 11.

## Building programs

`tcc` and `leptos-cc` (also `cc`), the C compiler, are in
`docs/tinycc.md`; `patch`, `install`, `diff` and `awk` above.

### ar, ranlib

```
ar rcs libx.a a.o b.o     put files in, replacing those of the same name
ar q libx.a c.o           add at the end          ar d libx.a b.o   take out
ar t[v] libx.a            list                    ar x libx.a [name...]  extract
ar p libx.a name          print                   ranlib libx.a     the index anew
```

GNU's archives, long names and the index of symbols included; the same
files give the same bytes as GNU's `ar` with `D`: owners and times are
written as 0. `u` replaces always (there is no time in the archive to
compare). `a`, `b`, `i`,
`m`, `N` and thin archives (`T`) are not there. A name that leads out of
the folder is not extracted.

### strip

```
strip prog lib.so           without symbols and debug information, in place
strip -o small prog         the result in another file
strip -g prog               debug information only
strip -R .comment prog      this section too
```

What a program loads stays byte for byte. Object files and archives are
left as they are (GNU's `strip -g x.o` makes them smaller).

### mkpack

```
mkpack [--strict] [--needs-ok=lib] out.lapp manifest.json bin/app=app ...
```

The devkit's `mkpack`: an app pack from its manifest and files, checked
and, when `PACK_KEY` names a minisign secret key, signed
(`docs/manifest.md`, `docs/signing.md`). `pkg install` refuses an unsigned
pack without `--allow-untrusted`.

### devkit

```
devkit update | list | install name | build name
devkit remove name | clean name | log name | key
```

Downloads the DevKit's ports and examples, builds them here and installs
them. Not as root: it asks through `sudo` when it installs. See
`docs/devkit-ports.md`.

### pkg-config

```
pkg-config --cflags --libs sdl2 zlib       what to compile and link with
pkg-config --exists 'libpng >= 1.6'        is it here? (the exit status)
pkg-config --modversion zlib
pkg-config --variable=includedir ogg
pkg-config --list-all
```

The libraries in `/lib` have their `.pc` files in `/usr/lib/pkgconfig`, by
the names they have on Linux (`tools/mkpc.sh`); `PKG_CONFIG_PATH` adds
folders, `PKG_CONFIG_LIBDIR` replaces that one. Also there:
`--cflags-only-I`, `--cflags-only-other`, `--libs-only-l`, `--libs-only-L`,
`--libs-only-other`, `--static`, `--atleast-version`, `--exact-version`,
`--max-version`, `--define-variable`, `--print-requires`,
`--print-variables`, `--print-errors`, `--silence-errors`. The flags come
in the order of freedesktop.org's 0.29.

## The system

### ps

```
ps [-u user] [-p pid]
```

Every process: `PID PPID PGID SID USER S TIME NAME`, sorted by PID.
PGID and SID are its process group (a shell's job) and session. The
state is `R` for a process that is alive (the kernel does not tell
running, ready and waiting apart), `T` stopped (SIGSTOP), `S` spawned but
not started, `X` exiting, `Z` ended but not yet waited for. TIME is
sampled at each timer tick, so a process that mostly waits shows
`00:00:00`. `kill PID` asks one to end (yours, or any as root).

### date

```
date                 Fri Dec 18 05:46:25 CET 2026
date +FORMAT         date +%Y-%m-%d, date '+%H:%M:%S', +%s (seconds since 1970)
date -u              in UTC
date -d @SECONDS     that moment, not now
date -r FILE         the file's last change
date -I, date -R     2026-12-18 / Fri, 18 Dec 2026 05:46:25 +0100
date -s TIME         set the clock (root): '2026-12-18 14:30[:05]', 14:30 (today), @SECONDS
```

FORMAT takes `strftime`'s conversions. The time zone is `$TZ`: a POSIX
TZ rule (`CET-1CEST,M3.5.0,M10.5.0/3`) or a zone's name
(`TZ=Asia/Tokyo date`). The login sets `TZ` to the system's zone; without
`TZ`, `date` reads the system's zone itself. `date -s` reads TIME in that
zone (in UTC with `-u`), sets the clock through the rtc driver and prints
the new time (`settings.md`, "Setting the clock").

### timezone

```
timezone              Europe/Budapest  CET  UTC+01:00
timezone -l [TEXT]    the zones (whose names hold TEXT, any case), with their offsets now
timezone -r [ZONE]    the zone's POSIX TZ rule: CET-1CEST,M3.5.0,M10.5.0/3
timezone ZONE         make it the system's zone (root: sudo timezone Europe/Budapest)
```

### timesync

```
timesync -n [SERVER]  ask a time server how far our clock is off (anyone)
timesync -q [SERVER]  set the clock from it now (root: sudo timesync -q)
timesync -s           the service's last result
timesync              the service (started at boot): sets the clock every hour
```

The servers, the interval and whether the service sets the clock at all
are in `/etc/timesync` (`settings.md`, "Setting the clock from the
internet").

The zone is kept in `/etc/timezone`. The clocks on the screen follow a
change within half a minute; other programs see it from the next login
(`settings.md`, "Date and Time").

### netcfg

```
netcfg                                 the network now: link, DHCP or fixed, address, router, DNS, lease
netcfg dhcp [dns ADDR]                 the address from DHCP (root); with dns, our own DNS server
netcfg static ADDR[/SIZE] ROUTER [dns ADDR]    a fixed address (root): netcfg static 10.0.2.15/24 10.0.2.2
netcfg reload                          read /etc/network again, after editing it (root)
```

The settings are kept in `/etc/network` (`settings.md`, "Network"). With
DHCP, `netcfg` waits up to 15 seconds for the new address.

### poweroff, reboot

```
poweroff                  turn the computer off now
reboot                    restart it now
```

For root and the members of the group `wheel`, without `sudo`. They ask
nothing and wait for no program, so save your work first. The computer's
power button turns it off in the same way, also when nobody is logged in.
On some laptops the button is reported in a way LeptOS does not
understand yet; holding it down for a few seconds always works.

### hostname

```
hostname                  this computer's name
hostname NAME             change it, for good (root: sudo hostname NAME)
```

A name is 1 to 63 letters, digits and hyphens, with no hyphen at either
end. It is kept in `/etc/hostname` and told to the network
(`networking.md`, "The computer's name"). `$HOSTNAME` has the new one from
the next login.

### fw

```
fw [status]                    the firewall: on or off, the defaults, counters, the rules with theirs
fw log                         what it blocked lately, the newest first
fw on | off                    (root, as are the rest)
fw default in|out allow|drop|reject
fw logging yes|no              blocked connections in netd's log
fw ping yes|no                 answer pings no rule decides
fw flood N                     new TCP connections a second one address may open (0: no limit)
fw scans yes|no                notice port scans
fw add RULE...                 a rule at the end: fw add allow in tcp port 22
fw insert N RULE...            a rule before rule N
fw delete N
fw apply FILE                  a whole rule file, checked first
fw reload                      read /etc/firewall.conf again, after editing it
```

A rule is `allow|drop|reject in|out [tcp|udp|icmp] [from|to ADDR[/BITS]]
[port N[-M]] [type T] [app NAME | program PATH | user NAME]`
(`firewall.md`): `sudo fw add drop out program /bin/git`. Changes end with
`fw: done`.

### passwd, useradd, userdel, usermod

```
passwd                         your own password: the new one twice, then your current one on the trusted prompt
passwd NAME                    NAME's new password, twice (root)
passwd --stdin NAME            NAME's new password, one line of input (root)
passwd -l NAME                 lock NAME's account: no password logs in (root)
useradd [-a] [-p] NAME [FULL NAME...]  a new account, uid 1000 and up (root); -a an administrator, -p a password
useradd --stdin NAME ...       the password from one line of input
userdel [-r] NAME              remove the account (root); -r its home too, if it is /home/NAME
usermod -a NAME, -A NAME       make NAME an administrator (the group wheel), or not (root)
usermod -v NAME, -V NAME       let NAME have virtual machines (the group virt), or not (root)
usermod -s NAME, -S NAME       let NAME add and link sound nodes (the group audio), or not (root)
```

Anyone may change their own password. An administrator may use `sudo`.
The last administrator stays one, and root and the system's accounts
(uid below 1000) are not removed (`settings.md`, "Users").

### disks

```
disks [DISK...]                        the disks; as root with their partitions and free space
disks new DISK SIZE|rest [ext2|ratfs|fat|exfat [LABEL]]   a partition, formatted and mounted (root)
disks delete DISK N                    partition N, if nothing uses it (root)
disks format DEVICE ext2|ratfs|fat|exfat [LABEL]   an empty filesystem: what was there is lost (root)
disks mount DEVICE                     checked, then mounted under /mnt (root)
disks unmount DIR                      its server stops; the volume is left clean (root)
disks eject DISK                       a USB stick or a disc, safe to take out (root, or
                                       the user at the screen)
disks automount DISK                   every volume on it mounted (what usbstor and
                                       satacd run when a stick or disc comes)
disks automount --fixed                the same for every SATA and NVMe disk but the
                                       system's (at boot, from /kernel/launch.list)
```

A SIZE is bytes or `100M`, `2G`, `512K`; `rest` is all of the biggest free
space. Partitions are named for their disk: `disk3`, `part2`, `sata0p1`,
`usb0p1`. USB sticks are `usb0`..`usb7`, CD/DVD drives `cd0`..`cd7`. The
system's partitions, and anything mounted or in use, are refused
(`settings.md`, "Disks"). Ejecting unmounts the disk's volumes first
(refused while a file there is open), then stops the stick or opens the
tray (`usb.md`, `cdrom.md`).

### fsinfo

```
fsinfo                  the RatFS and ext2 volumes, each with its UUID (root)
fsinfo UUID...          about one of them (root)
```

```
$ sudo fsinfo 1c0de5f2-7a34-4b6e-9d21-5f0c8a7b3e19
Volume:             disk1, mounted at /
Partition's UUID:   1c0de5f2-7a34-4b6e-9d21-5f0c8a7b3e19
File system:        RatFS, version 11
Features:           permissions, symbolic links, names of 123 bytes, big files, named pipes, modification times
Block size:         4 KiB (4096 bytes)
Maximum file size:  4 TiB (4402345697280 bytes)
Partition size:     24 GiB (25769803776 bytes)
File system size:   23 GiB (25769799680 bytes)
Journal:            on (64 KiB)
State:              in use
```

A device (`disk1`), a mount point (`/`) or an ext2 label does as well as
the UUID. ext2 keeps a UUID of its own; RatFS has none, so its volumes go
by their partition's: on a GPT disk the partition's GUID, on an MBR disk
the disk's signature and the partition's number (`1a2b3c4d-01`). The
features of ext2 have the names `mke2fs` uses; an ext3 or ext4 volume is
called that. It only reads, so the volume may be mounted; what is wrong
with a volume is for `fsck.ratfs` and `fsck.ext2` (`fsck.md`).

### crashsave

```
crashsave            a crash record from the last boot to /var/log/crash-<date>.txt
crashsave --show     print the record (if there is one), keep it
crashsave --panic    a test: the kernel panics now
crashsave --fault    a test: a page fault in the kernel
```

Root only. A kernel panic shows what happened on a blue screen (the
message, a backtrace by function name, the last kernel messages) and
keeps the same text in RAM, where a restart without switching off
usually finds it. `/kernel/launch.list` runs `crashsave` at every boot:
it writes the record (0640, group `log`), shows a notification, and the
kernel forgets it. `panic=<s>` on the kernel command line restarts the
machine that many seconds after a panic; without it, the screen stays.
VirtualBox clears RAM when a VM is reset (unless
`VBoxInternal/PGM/ZeroRamPagesOnReset` is set to 0); QEMU keeps it.

### hwreport

```
sudo hwreport          onto the first USB stick with a FAT volume
sudo hwreport /tmp     into a folder
```

Root only. It writes a folder `leptos-hwreport-<date>-<time>` holding:

- `report.txt`: LeptOS's version, and the boot (firmware, loader, kernel
  command line, where the kernel was loaded, RAM, the clock and the tick).
  Then the processor (CPUID: name, family, features), each core (started,
  running tasks, its APIC timer and TSC offset), `/proc/interrupts`, and
  the firmware's memory map. Then every PCI function, with the LeptOS driver that takes
  it or why none does (an IDE-mode SATA controller, an unknown Ethernet
  card). Then the ACPI tables, `disks list` and `netcfg`.
- `pci.txt`: each function's first 256 bytes of configuration space.
- `acpi/<SIG>.dat`: each ACPI table as the firmware wrote it. `iasl -d
  DSDT.dat` decompiles one on another machine.
- `klog.txt`: the kernel log of this boot (as much of it as is kept).
- `crash-*.txt`: the crash records in `/var/log`.

The kernel gives it the raw facts through `SYS_HWINFO` (`rat/hwinfo.h`,
root only). The Settings panel Hardware Report runs it (`settings.md`).

### mkfs.fat

```
mkfs.fat [-t fat|fat32|exfat] [-L LABEL] [-f] DEVICE
```

An empty FAT (FAT12, FAT16 or FAT32, whichever suits the size), FAT32 or
exFAT volume filling DEVICE, labelled LABEL (11 characters at most). `-f`
formats over a filesystem or a partition table that is there. Root only.
`fat.md`.

### mkfs.ratfs

```
mkfs.ratfs [-f] [-b 512|2048|4096] [-i INODES] [-j] DEVICE
```

An empty RatFS filling DEVICE; `-j` gives it a journal, `-f` formats over a
filesystem or a partition table that is there. Root only. `ratfs_spec.md`.

### mkiso

```
mkiso [-V LABEL] [-no-rock] [-q] -o IMAGE.iso FOLDER
```

An ISO 9660 image of FOLDER, with Rock Ridge (Unix names, modes, links)
and Joliet (Windows names) on it; `-no-rock` leaves Rock Ridge out. The
label is FOLDER's name unless `-V` gives one. `cdrom.md`.

### burn

```
burn info  cdN                        the drive, the disc, its room
burn blank [-full] cdN                erase a CD-RW or DVD-RW
burn write [-speed N] [-dummy] [-verify] [-noeject] [-q] cdN IMAGE.iso
```

Writes an image to a blank CD-R/RW, DVD-R/RW or DVD+R, or over a DVD+RW
or DVD-RAM, and closes the disc. `-dummy` goes through it with the laser
off, `-verify` reads the disc back. Root only; not on a mounted disc.
Untried on a real drive yet: `cdrom.md`.

### lp

```
lp [-d PRINTER] [-n COPIES] [-t TITLE] [-o OPTION] [FILE...]    ls -l | lp
lp -O OUT.pdf [FILE]           no printer: a PDF file
lp --dialog [FILE...]          the desktop's print dialog first
lp --find                      printers that answer on this network
lp --printers                  yours, the usual one first
lp --queue                     lp --cancel ID
```

Prints text (UTF-8, in a fixed-width font, long lines go on in the next
one), pictures, and PDF and JPEG files as they are if the printer takes
them. `-d` takes a printer's name or an address
(`ipp://192.168.1.20/ipp/print`); without it `$LPDEST`, or the usual one.
Options: `sides=one-sided`, `two-sided-long-edge` or
`two-sided-short-edge`; `media=A4` (or `iso_a4_210x297mm`); `gray`;
`pages=2-5`. `lp` ends as soon as the job is in the queue; how it went is a
notification: `printing.md`.

### clip

```
clip [TEXT...]                 copy the text, or the standard input:  ls | clip
clip --files [--cut] FILE...   copy files, or cut them, for Files to paste
clip --image PICTURE           clip --sound FILE.wav
clip -o [FILE]                 what is on the clipboard, to the output or FILE
clip -i                        what is there, in words; 1 if it is empty
clip --clear                   empty it
```

The desktop's clipboard, from its user's Terminal. Text is at most 4096
bytes; longer is an error. `clip -o` gives a picture as PNG, a sound as
WAV and files as a name a line: `clipboard.md`.

### uname, whoami, id, env, which

```
uname [-asnrvmo]          the system's name (LeptOS); -a: name, host, release, version, machine
whoami                    the user's name
id [USER]                 user and groups, numbers and names
id -u|-g|-G [-n] [USER]   only the user, the group or all groups: the number, -n the name
env                       the environment
env [-i] [-u NAME] [NAME=value...] cmd args    cmd with the environment changed
which [-a] name...        where a command's program is ($PATH, then a pack's command)
```

`env -i` starts from an empty environment. `which` does not know the
shell's built-ins and functions: `type` in the shell does.

### sleep, true, false, clear, basename, dirname

```
sleep 5             sleep 0.25          sleep 2m 30s (s m h d, added up)
true, false         succeed, fail (for programs that run commands without a shell)
clear               clear the terminal
basename /usr/lib/x.so .so     x        basename -a p...    basename -s .c p...
dirname /usr/lib/x.so          /usr/lib
```

### screenshot

```
screenshot                 the screen to ~/Pictures/Screenshot-<date>-<time>.png; prints the name
screenshot -w              the active window, with its frame
screenshot -a              ask where to save it (the Save dialog)
screenshot -d 5 FILE       wait 5 seconds, then save to FILE
screenshot -c              onto the clipboard, not into a file
screenshot -q ...          no sound and no note in the strip
```

The keys PrtSc, Alt+PrtSc, Shift+PrtSc and Ctrl+PrtSc run it. Only the
desktop's user and root may: `docs/screenshots.md`.

### wndls

```
wndls                      the windows on the desktop, the frontmost first
wndls -j                   the same as JSON (--json), for scripts and tests
```

```
  ID   PID USER       POSITION    SIZE       STATE              TITLE
   7   104 jack       359,307     650x432    focused            Terminal
   6   103 jack       199,155     614x364    hidden,dialog      Settings
   2    85 jack       0,22        1024x746   desktop            desktop
```

Position and size are the whole window's, its frame included; the JSON also
has its content's (`content_x`, ...), which is what a program's mouse events
count from. It only looks: it moves and closes nothing. The desktop's user
and root may, but not while the screen is locked or a password is asked for
(`WIN_LIST` in `docs/display.md`).

### pads

```
pads                       the game pads plugged in: id, type, buttons, axes, USB ids, name
pads watch [N]             print each change, until Ctrl-C (or N changes)
pads state ID              a pad's state now
pads rumble ID [MS]        make it rumble (1000 ms, both motors at half)
```

Root and the user at the screen only. See `docs/gamepads.md`.

### kill, sudo, mount, umount

```
kill PID...                send SIGTERM: asks processes to end (your own; root: any)
kill -9 PID, kill -s KILL  SIGKILL, which cannot be caught; any signal by name or number
kill -- -PGID              a whole process group; kill -l lists the signals
kill %1                    (the shell's kill) a job of this shell: its whole group
sudo cmd args              run a command as root, after the password on the display's trusted prompt
sudo -u NAME cmd args      ... as the user NAME
sudo [-u NAME] -s          a shell: root's, or NAME's
mount                      what is mounted where
mount SERVER DIR           route DIR to a filesystem server (root)
umount DIR                 remove a mount (root)
```

`sudo` is for the members of the group `wheel`; the command shares the terminal
and starts in the current folder, which the prompt shows when it is not `/`.
Ctrl+C and Ctrl+Z work on it as on any command, and `sudo` ends with its exit
code. The password is always your own, also with `-u`, and the prompt says as
whom the command will run. The command gets the other user's `HOME` and `USER`,
not your environment. A name without a `/` is looked for in `/bin`,
`/sbin`, `/usr/local/bin` and then among the packs (`/apps/NAME/bin/NAME`),
whatever your `PATH` says; with `-u` not in `/sbin` (its full path still
works). `./name` is the one in the current folder. Root's
own `PATH` has `/sbin` too.

### daemon

```
daemon [list]                 every daemon: state, pid, at boot, restarts
daemon status NAME            one, in full (why it failed, too)
daemon start|stop|restart NAME
daemon pause|resume NAME      SIGTSTP (on_pause, then frozen) / SIGCONT (on_resume)
daemon enable|disable NAME    whether it starts at boot
daemon reload                 read /etc/daemons again
daemon log NAME [-n LINES]    the end of its log (20 lines)
```

Anyone may list; the rest is root's (`sudo daemon ...`). See `docs/daemons.md`.

## Other programs in /bin

| Programs | Where they are described |
|---|---|
| `sh` | `docs/shell.md` |
| `pkg`, `applaunch`, `open` | `docs/manifest.md`, `docs/file_types.md` |
| `ping`, `ifconfig`, `netstat`, `arp`, `nslookup`, `traceroute`, `telnet`, `nc`, `wget`, `curl` | `docs/networking.md` |
| `soundctl`, `record` | `docs/sound.md` |
| `notify` | `docs/gfx_api.md` |
| `glinfo` | `docs/opengl.md` |
| `fontbake` | `docs/form_dialog.md` |
| `git` | `docs/git.md` |
| `tcc`, `leptos-cc` (`cc`) | `docs/tinycc.md` |
| `minisign`, `age`, `age-keygen`, `ssh-keygen` | `docs/signing.md` |
| `ffmpeg`, `ffprobe` | `docs/video.md` |
| `mkfs.ext2` | `docs/ext2.md` |
| `fsck.ratfs`, `fsck.ext2` (in `/sbin`) | `docs/fsck.md` |
| `leptinstall`, `lpatch`, `sysupgrade` (in `/sbin`) | `docs/install.md`, `docs/patching.md`, `docs/upgrading.md` |
| `lua` | `docs/lua_api.md` (`lua --test`: a pack's unit tests; `lua -m`: the modules, and what one offers) |
| `settings`, `timeset`, `netset`, `userset`, `diskset` | `docs/settings.md` |
| `edit`, `logview`, `terminal`, ... | the windows of the desktop |
