# The shell

`/bin/sh` is LeptOS's shell: the Terminal window starts it, and scripts
run on it. It speaks most of the POSIX shell language, so a script
written for `dash` or `bash --posix` mostly runs unchanged. The tools it
runs are in `docs/commands.md`.

```
sh                       commands from the terminal (a prompt), or from standard input
sh -c 'text' [name args] run text; name is $0, args are $1...
sh file [args]           run a file of commands
./file                   a script that starts with #!/bin/sh (and is executable)
```

`help` lists the built-ins and the language in short.

## At the prompt

The default prompt is `user:~/dir$ ` (`#` for root), in colour. While a
command is typed the shell edits the line itself:

| Keys | What they do |
|---|---|
| Left, Right, Home, End (Ctrl-B, Ctrl-F, Ctrl-A, Ctrl-E) | move |
| Backspace, Delete (Ctrl-D on a character) | delete one character |
| Ctrl-U, Ctrl-K, Ctrl-W | delete to the start, to the end, a word back |
| Up, Down (Ctrl-P, Ctrl-N) | earlier and later commands |
| Tab | complete a command (the first word) or a path; twice: the choices |
| Ctrl-L | clear the screen |
| Ctrl-C | drop the line, and a command it continues |
| Ctrl-D on an empty line | end the shell |

A command that goes on (an open quote, `if` without `fi`, a line ending
in `|` or `\`) gets the second prompt, `> `, until it is whole; then it
runs. History is kept in `~/.sh_history`, the last 500 lines, and is
there in the next Terminal too.

`~/.shrc` runs when an interactive shell starts: the place for `PS1`,
`PATH`, functions and exported variables.

`PS1` and `PS2` take these escapes:

| Escape | Is |
|---|---|
| `\u` | the user's name |
| `\h` | the host name |
| `\w` | the working directory, `~` for the home directory |
| `\W` | its last part |
| `\$` | `#` for root, else `$` |
| `\n`, `\e`, `\\` | a newline, ESC (for colours: `\e[92m`), a backslash |
| `\[`, `\]` | accepted, and mean nothing (the editor measures escapes itself) |

```
PS1='\W\$ '                       # dir$
PS1='\e[1m\u@\h\e[0m \w\n\$ '     # bold user@host, the directory, $ on a line of its own
```

### Programs that run

Each command line is a *job*. While it runs, the keys go to it, not to
the shell:

| Keys | What they do to the job in front |
|---|---|
| Ctrl-C | end it (SIGINT); a loop it ran in ends too, and so does a loop of built-ins alone, a `read` or a `wait` |
| Ctrl-\ | end it (SIGQUIT) |
| Ctrl-Z | stop it (SIGTSTP): the shell says `[1]+  Stopped` and prompts again |

A command ending in `&` runs in the background: the shell prints its job
number and process number (`[1] 42`) and prompts at once. A background
job that reads from the terminal stops until you bring it in front
(`Stopped (tty input)`). When a background job ends, the shell says so
before the next prompt (`[1]+  Done`).

```
$ make > build.log &          # behind; you go on typing
[1] 42
$ vi notes.txt                # Ctrl-Z to step out of it
[2]+  Stopped               vi notes.txt
$ jobs
[1]-  Running               make > build.log
[2]+  Stopped               vi notes.txt
$ fg                          # back into vi (the newest job, %+)
$ kill %1                     # end make
```

Jobs are named `%1`, `%2` ..., `%+` or `%%` (the newest), `%-` (the one
before), `%vi` (the job whose command starts with `vi`) or `%?notes`
(whose command has `notes` in it). `exit` with a stopped job only warns
the first time ("There are stopped jobs."); the second ends them and the
shell. Closing the window sends SIGHUP to every job. How it works is in
`docs/signals.md`.

## Words and quoting

| Written | Is |
|---|---|
| `'text'` | exactly the text: nothing inside is special |
| `"text"` | the text, with `$...`, `` `...` `` and `\` (before `$ ` `` ` `` `"` `\` and a newline) still working |
| `\c` | the character c itself; `\` and a newline: the line goes on |
| `# ...` | a comment, to the end of the line (at the start of a word) |

Unquoted, the result of an expansion is split into words at spaces, tabs
and newlines (or the characters in `$IFS`), and a word with `*`, `?` or
`[...]` becomes the file names it matches, sorted (or stays as written
if none match; `set -f` turns that off). Quoted, it stays one word:
`"$file"` is the way to use a name that may hold spaces.

## Variables and expansions

```
name=value           set (no spaces around =); export name to pass it to programs
X=1 prog             prog gets X; the shell keeps none
$name ${name}        the value
~ ~user              a home directory, at the start of a word
```

| Form | Gives |
|---|---|
| `${X:-word}` | X, or word if X is unset or empty (`${X-word}`: only if unset) |
| `${X:=word}` | the same, and X is set to word |
| `${X:+word}` | word if X is set and not empty, else nothing |
| `${X:?message}` | X, or the message on standard error and the script stops |
| `${#X}` | the length of X |
| `${X#pat}` `${X##pat}` | X without the shortest / longest start matching pat |
| `${X%pat}` `${X%%pat}` | X without the shortest / longest end matching pat |
| `$(command)` `` `command` `` | what the command prints, without trailing newlines |
| `$((expression))` | arithmetic |

```
f=/usr/lib/libz.so.1
echo ${f##*/} ${f%/*} ${f%.so*}     # libz.so.1 /usr/lib /usr/lib/libz
n=$(ls | wc -l); echo "$((n * 2)) halves"
```

Arithmetic is on 64-bit integers with C's operators: `+ - * / %`,
`<< >>`, `< <= > >= == !=`, `& ^ |`, `&& ||`, `! ~`, `?:`, the
assignments `= += -= *= /= %= <<= >>= &= ^= |=`, and `++`/`--`.
Variables are used with or without `$`: `$((i + 1))`, `$((i += 2))`.
Numbers may be written as `0x1F` or `017` (octal).

Special parameters:

| Name | Is |
|---|---|
| `$?` | the status of the last command (0 is success) |
| `$$` | the shell's process number (in `( )` and `$(...)` still that of the shell they are in) |
| `$!` | the process number of the last `&` command |
| `$#` | how many arguments the script or function got |
| `$0` | the script's name; `$1`...`$9`, `${10}`: its arguments |
| `"$@"` | all the arguments, each a word of its own (the way to pass them on) |
| `$*` | all the arguments, as one word when quoted |
| `$-` | the options that are on (`f`, `x`, `e`, `u`, `i`) |

The shell sets `PWD` and `OLDPWD` (`cd -` goes back). `PATH` says where
programs are looked for; when it is unset, `/bin`.

## Commands

```
a ; b         a, then b
a && b        b only if a succeeded       a || b    b only if a failed
a | b | c     a pipeline: each one's output is the next one's input
! a           the status turned round
a &           a in the background
( a ; b )     in a shell of its own: cd and variables inside stay inside
{ a ; b ; }   a group, in this shell (the spaces and the last ; matter)
```

A pipeline's status is its last command's. A command is looked for as a
function, then a built-in, then a program in `$PATH`, then a pack's
command (`/apps/NAME/bin/NAME`, so installed apps run by name).

### Redirections

| Written | Does |
|---|---|
| `> file` | standard output to the file, emptied first (`>|` too) |
| `>> file` | standard output added to the end of the file |
| `< file` | standard input from the file |
| `<> file` | the file opened for reading and writing |
| `2> file`, `2>> file` | the same for descriptor 2 (standard error); any number works |
| `2>&1` | descriptor 2 goes where 1 goes now (`>&2`: output to standard error) |
| `n>&-` | descriptor n closed |
| `<< END` | a here-document: the lines up to `END` are standard input |
| `<<- END` | the same, with leading tabs taken off |

Order matters as in other shells: `cmd > log 2>&1` sends both to the log,
`cmd 2>&1 > log` only standard output. In a here-document, `$...` and
`` `...` `` work unless the word is quoted (`<< 'END'`).

```
sort names.txt > sorted.txt 2> errors.txt
cat > notes.txt << EOF
written on $(date +%Y-%m-%d)
EOF
```

## Control flow

```
if test -f "$f"; then echo file; elif [ -d "$f" ]; then echo dir; else echo none; fi

while read -r line; do echo "> $line"; done < input.txt
until ping -c 1 host > /dev/null; do sleep 1; done

for f in *.txt; do wc -l "$f"; done
for arg; do echo "$arg"; done                # the arguments ("$@")

case $file in
    *.tar.gz | *.tgz) tar xzf "$file" ;;
    *.zip)            unzip -q "$file" ;;
    *)                echo "what is $file?" ;;
esac
```

`break [n]` and `continue [n]` leave or go on with a loop (n loops out).
A loop or `if` can be redirected or piped as a whole: `done > out.txt`,
`cmd | while read x; do ...; done`.

### Functions

```
greet() {
    local name=${1:-world}       # a variable of this call only
    echo "hello, $name"
    return 0                     # the function's status
}
greet; greet jack
```

A function sees its arguments as `$1`... and `$#`; `$0` stays the
script's. Functions are passed on to the shells started for `( )`,
pipelines and `$(...)`.

### Scripts

A script is a file of commands. With `#!/bin/sh` as its first line and
`chmod 755`, it runs as a program, from the shell and from any other
program (`#!` works in `posix_spawn` for everything, so `#!/bin/lua`
scripts run the same way). Without `#!`, `sh file args` runs it.

```
sh [-efuxi] [file [args]]           sh [-efuxi] -c 'commands' [name [args]]
sh [-efuxi] -s [args]               commands from standard input
```

Its options, on that line or with `set` (`+e` turns `-e` off again):

| Option | Does |
|---|---|
| `set -e` | stop at the first command that fails (not in `if`, `while`, `&&`, `||` and `!`) |
| `set -x` | print each command, with a `+ ` before it, to standard error before it runs |
| `set -f` | no globbing |
| `set -u` | using a variable that is not set is an error (`${X-}` is not), and ends a script |
| `set -- a b c` | set `$1 $2 $3` |

```
#!/bin/sh
# backup DIR...: a dated .tgz of each directory, in ~/backups
set -e
mkdir -p ~/backups
for dir; do
    [ -d "$dir" ] || { echo "$dir: not a directory" >&2; exit 1; }
    out=~/backups/$(basename "$dir")-$(date +%Y%m%d).tgz
    tar czf "$out" "$dir"
    echo "$out: $(du -h "$out" | cut -f1)"
done
```

## Built-ins

Commands the shell runs itself, because they change the shell or are
used too often in scripts to start a program each time:

| Built-in | Does |
|---|---|
| `cd [dir]`, `cd -` | change the working directory (home without one; back with -; an empty name is an error) |
| `pwd` | print it |
| `echo [-n] args` | print the arguments (`-n`: no newline); escapes are not read: use `printf` |
| `printf format args` | formatted output, as `/bin/printf` (`docs/commands.md`) |
| `read [-r] [-p prompt] name...` | a line from standard input, split into the names (the last takes the rest); `-r`: backslashes are kept; status 1 at the end |
| `test expr`, `[ expr ]` | see below |
| `export name[=value]` | pass the variable to programs (alone: list them) |
| `unset [-f] name` | remove a variable (a function with -f) |
| `local name[=value]` | a function's own variable |
| `set [-efux] [-- args]` | options and arguments (alone: list the variables) |
| `shift [n]` | drop the first n arguments (1) |
| `exit [n]`, `return [n]` | leave the shell / the function, with status n |
| `break [n]`, `continue [n]` | leave a loop / go on with the next round |
| `. file`, `source file` | run the file in this shell (its variables and functions stay) |
| `eval args` | run the arguments as a command |
| `exec cmd args` | become the command; with only redirections: they stay for the rest of the shell |
| `command -v name` | where a command is (or that it is a built-in) |
| `type name` | what a name is: a function, a built-in, a program (its path) |
| `getopts optstring name` | the next option of the arguments, as `getopt` in C (`OPTARG`, `OPTIND`) |
| `umask [mode]` | the mask for new files' permissions (octal) |
| `jobs` | the jobs, running or stopped (`+` the newest, `-` the one before) |
| `fg [job]` | bring a job in front (a stopped one goes on) and wait for it |
| `bg [job]` | let a stopped job go on behind |
| `wait [pid or job]` | wait for one (or every) background job; its status |
| `kill [-SIG] pid or job` | send a signal (TERM if none) to a process or a whole job; else as `/bin/kill` |
| `trap 'cmds' SIG...` | run cmds when the signal comes, between commands (`EXIT`: when the shell ends, however it does; `$?` is then the status it ends with) |
| `trap '' SIG`, `trap - SIG` | ignore the signal / go back to the default; `trap` alone lists them, `trap -l` names them |
| `true`, `false`, `:` | succeed, fail, succeed |
| `help` | this list, short |

`test` (and `[`) is true (status 0) or false (1):

| Test | True when |
|---|---|
| `-e f`, `-f f`, `-d f`, `-L f` (`-h f`) | f is there / a regular file / a directory / a symbolic link |
| `-r f`, `-w f`, `-x f`, `-s f` | f may be read / written / run, or is not empty |
| `-p f`, `-b f`, `-c f`, `-S f` | f is a pipe / block device / character device / socket |
| `f1 -nt f2`, `f1 -ot f2` | f1 changed later / earlier than f2 (to the second; a time not known is oldest) |
| `-z s`, `-n s`, `s` | s is empty / not empty / not empty |
| `a = b`, `a != b`, `a < b`, `a > b` | the strings are equal, differ, sort before, after |
| `a -eq b` (`-ne -lt -le -gt -ge`) | the integers compare so |
| `! e`, `e -a e`, `e -o e`, `( e )` | not, and, or, grouping |

```
getopts example:
    while getopts "vo:" opt; do
        case $opt in
            v) verbose=1 ;;
            o) out=$OPTARG ;;
            *) echo "usage: $0 [-v] [-o file] args" >&2; exit 2 ;;
        esac
    done
    shift $((OPTIND - 1))
```

## Not here

Next to bash or a full POSIX shell, these are missing: aliases, the
`[[ ]]` test, arrays, `${X/a/b}`, brace expansion `{a,b}`, process
substitution `<(...)`, `select`, and `history` as a command (the history
is in `~/.sh_history`).

## How it works

The shell does not use `fork`. It starts programs with `posix_spawn`, which
takes the descriptor changes a child needs (its pipes and redirections)
as a list. What must run in a process of its own but is not a program
(a pipeline's built-ins and loops, `( )`, `$(...)`, `&`) is given to a
new `sh -c` with the text to run and the shell's functions, variables,
options, `$?`, `$$` and `$!` in front. With job control, each job is a process group of
its own, and the job in front owns the terminal (`docs/signals.md`). Pipes between processes are kept by the pty
service. Every descriptor the shell opens for itself is close-on-exec,
so a reader sees the end of a pipe as soon as its writers finish.

Sources: `src/user/apps/sh/` (`sh.h` says how the parts fit: `lex.c`,
`parse.c`, `expand.c`, `arith.c`, `exec.c`, `builtin.c`, `test.c`,
`var.c`, `line.c`). `shtest` checks the language and the tools at every
boot (`src/user/apps/shtest/shtest.c`).
