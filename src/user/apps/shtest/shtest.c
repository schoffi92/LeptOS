/*
 * shtest - checks of the shell language and scripts at boot (docs/shell.md).
 *
 * Each case is a script for "/bin/sh -c", run in /tmp/shtest with its
 * stdout and stderr caught through one pipe, and the text it must print
 * and the status it must end with. The language's cases use only the
 * shell's built-ins and the oldest tools (echo, cat, ls, touch), so a
 * failure there points at the shell; then each tool in /bin is run at
 * least once (docs/commands.md), and a script file puts them together.
 */

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static const struct {
    const char *script;
    const char *want;           /* stdout and stderr, in the order written */
    int status;
} cases[] = {
    /* words and quoting */
    { "echo hello   world", "hello world\n", 0 },
    { "echo 'a  b' \"c  d\" e\\ f", "a  b c  d e f\n", 0 },
    { "echo \\$X \"\\$X\" '$X' \"\\a\"", "$X $X $X \\a\n", 0 },
    { "echo a; # a comment\necho b # another", "a\nb\n", 0 },
    { "echo a \\\nb", "a b\n", 0 },
    { "echo \"two\nlines\"", "two\nlines\n", 0 },
    /* variables */
    { "X=5; echo $X ${X} \"$X\" ${X}x", "5 5 5 5x\n", 0 },
    { "X='a   b'; echo $X; echo \"$X\"", "a b\na   b\n", 0 },
    { "echo ${U:-default} ${U-d2} ${E:+alt}; E=1; echo ${E:+alt}", "default d2\nalt\n", 0 },
    { "echo ${N:=set}; echo $N", "set\nset\n", 0 },
    { "echo ${N:?is missing}; echo not reached", "sh: N: is missing\n", 1 },
    { "F=path/to/file.tar.gz; echo ${F##*/} ${F%%.*} ${F#*/} ${F%.*} ${#F}",
      "file.tar.gz path/to/file to/file.tar.gz path/to/file.tar 19\n", 0 },
    /* ... the same in double quotes; what is quoted inside is plain text */
    { "F=path/to/file.tar.gz; echo \"a/${F##*/}=$F ${F%%.*} ${F#*/} ${F%.*}\"; S='*b*c'; X=b; echo \"${S#'*'} ${S#\"*\"} ${S##*$X} ${S%\\**}\"",
      "a/file.tar.gz=path/to/file.tar.gz path/to/file to/file.tar.gz path/to/file.tar\nb*c b*c *c *b\n", 0 },
    /* (argecho's exit code is its argc) */
    { "IFS=:; X=a:b::c; /apps/tests/bin/argecho $X 2>&1 >/dev/null; echo",
      "argecho: this went to stderr\n\n", 0 },
    { "IFS=:; X=a:b::c; /apps/tests/bin/argecho $X 2>/dev/null | cat",
      "argc = 5: [/apps/tests/bin/argecho] [a] [b] [] [c]\nGREETING=(none) cwd=/tmp/shtest\n", 0 },
    { "set -- a 'b c'; echo $# $2; /apps/tests/bin/argecho \"$@\" 2>/dev/null",
      "2 b c\nargc = 3: [/apps/tests/bin/argecho] [a] [b c]\nGREETING=(none) cwd=/tmp/shtest\n", 3 },
    { "GREETING=hi /apps/tests/bin/argecho 2>/dev/null; echo ${GREETING:-unset}",
      "argc = 1: [/apps/tests/bin/argecho]\nGREETING=hi cwd=/tmp/shtest\nunset\n", 0 },
    { "GREETING=x; /apps/tests/bin/argecho 2>/dev/null; export GREETING; /apps/tests/bin/argecho 2>/dev/null",
      "argc = 1: [/apps/tests/bin/argecho]\nGREETING=(none) cwd=/tmp/shtest\n"
      "argc = 1: [/apps/tests/bin/argecho]\nGREETING=x cwd=/tmp/shtest\n", 1 },
    { "echo ~ | cat; HOME=/h; echo ~/x", "/root\n/h/x\n", 0 },
    { "echo $? ; false; echo $?", "0\n1\n", 0 },
    /* globbing */
    { "touch a.txt b.txt c.c; echo *.txt; echo [ab].*; echo ?.c", "a.txt b.txt\na.txt b.txt\nc.c\n", 0 },
    { "echo \"*.txt\" \\*.txt '*'.txt *.none", "*.txt *.txt *.txt *.none\n", 0 },
    { "set -f; echo *.txt", "*.txt\n", 0 },
    { "X='*.c'; echo $X \"$X\"", "c.c *.c\n", 0 },
    /* lists */
    { "true && echo yes || echo no; false && echo yes || echo no", "yes\nno\n", 0 },
    { "! false && echo negated; ! true", "negated\n", 1 },
    { "false; true; false", "", 1 },
    { "echo \"$(exit 3) $?\"; false; echo $? $(exit 5) $?; X=$(exit 4); echo $?; Y=1; echo $?", " 3\n1 5\n4\n0\n", 0 },
    /* pipelines */
    { "echo through | cat | cat | cat", "through\n", 0 },
    { "pwd | cat; help | cat > help.txt; cat help.txt | cat > /dev/null; echo ok", "/tmp/shtest\nok\n", 0 },
    { "echo a | false", "", 1 },
    { "false | echo b", "b\n", 0 },
    /* redirections */
    { "echo hi > o.txt; cat o.txt; echo again >> o.txt; cat < o.txt", "hi\nhi\nagain\n", 0 },
    { "cat /nonexistent 2>/dev/null; echo $?", "1\n", 0 },
    /* ... of a native command (lib/cmdout.c): a pipe, a file it shares with
       others, one it adds to, another descriptor's */
    { "pkg verify /none | cat", "pkg: cannot open '/none': no such file or directory\n", 0 },
    { "(echo a; pkg verify /none; echo b) > n.txt; cat n.txt", "a\npkg: cannot open '/none': no such file or directory\nb\n", 0 },
    { "echo c > n.txt; pkg verify /none >> n.txt; echo d >> n.txt; cat n.txt", "c\npkg: cannot open '/none': no such file or directory\nd\n", 0 },
    { "pkg verify /none > /dev/null; echo $?; pkg verify /none >&2", "1\npkg: cannot open '/none': no such file or directory\n", 1 },
    { "cat /nonexistent 2>&1 | cat", "cat: /nonexistent: No such file or directory\n", 0 },
    { "echo to3 3>o3.txt >&3; cat o3.txt", "to3\n", 0 },
    { "cat < /nonexistent", "sh: /nonexistent: No such file or directory\n", 1 },
    { "> empty.txt; cat empty.txt; echo [$?]", "[0]\n", 0 },
    /* here-documents */
    { "X=hi; cat <<EOF\n$X there\n  two\nEOF\necho after", "hi there\n  two\nafter\n", 0 },
    { "cat <<'E'\n$X stays\nE", "$X stays\n", 0 },
    { "cat <<-E\n\t\ttabbed\n\tE", "tabbed\n", 0 },
    { "cat <<A | cat\nthrough a pipe\nA", "through a pipe\n", 0 },
    /* background */
    { "echo bg > bg.txt & wait; cat bg.txt", "bg\n", 0 },
    { "false & wait $!; echo $?", "1\n", 0 },
    /* a FIFO keeps the command waiting for its other side, not the shell */
    { "rm -f ff; mkfifo ff; cat < ff > ff.txt & echo first; echo through > ff; wait; cat ff.txt", "first\nthrough\n", 0 },
    { "rm -f ff; mkfifo ff; X='a b' env 2>&1 > ff | cat & grep ^X= ff; wait", "X=a b\n", 0 },
    { "rm -f ff; mkfifo ff; sleep 30 < ff & kill $!; wait $!; echo $?", "143\n", 0 },
    /* exec: the shell becomes the program */
    { "sh -c 'echo $$; exec sh -c \"echo \\$\\$\"' | uniq | wc -l | tr -d ' '", "1\n", 0 },
    { "sh -c 'exec cat /nonexistent 2>/dev/null; echo no'; echo $?; sh -c 'exec nosuch 2>/dev/null; echo no'; echo $?", "1\n127\n", 0 },
    { "sh -c 'exec cat <<E\nhere\nE\necho no'", "here\n", 0 },
    { "X=q; true && X=r & wait; echo $X", "q\n", 0 },
    /* built-ins, errors */
    { "cd /; pwd; cd - > /dev/null; pwd", "/\n/tmp/shtest\n", 0 },
    { "type cd; type cat; type nosuch", "cd is a shell built-in\ncat is /bin/cat\ntype: nosuch: not found\n", 1 },
    { "nosuchcmd; echo $?", "nosuchcmd: command not found\n127\n", 0 },
    { "Q=local; set | cat > vars.txt; cat vars.txt | cat > /dev/null; echo done", "done\n", 0 },
    { "set -x; echo traced", "+ echo traced\ntraced\n", 0 },
    { "exit 3; echo no", "", 3 },
    { "echo a |", "sh: unexpected end of input\n", 2 },
    { "echo 'open", "sh: unexpected end of input (open ')\n", 2 },
    { "echo a;;", "sh: syntax error near ';;'\n", 2 },
    /* scripts: control structures */
    { "if false; then echo y; elif true; then echo e; else echo n; fi", "e\n", 0 },
    { "i=0; while [ $i -lt 3 ]; do echo $i; i=$((i+1)); done", "0\n1\n2\n", 0 },
    { "i=0; until [ $i -ge 2 ]; do i=$((i+1)); done; echo $i", "2\n", 0 },
    { "for x in a 'b c'; do echo \"[$x]\"; done; set -- p q; for y; do echo $y; done",
      "[a]\n[b c]\np\nq\n", 0 },
    { "for i in 1 2; do for j in a b; do [ $j = b ] && continue 2; echo $i$j; done; done; "
      "for i in 1 2 3; do [ $i = 2 ] && break; echo $i; done", "1a\n2a\n1\n", 0 },
    { "for f in x.c y.txt; do case $f in *.txt|*.md) echo doc;; *.c) echo code;; esac; done",
      "code\ndoc\n", 0 },
    { "case '*' in \"*\") echo star;; *) echo any;; esac", "star\n", 0 },
    /* functions */
    { "f() { echo \"f:$1:$#\"; return 3; }; f a b; echo $?", "f:a:2\n3\n", 0 },
    { "g() { local X=in; echo $X; }; X=out; g; echo $X", "in\nout\n", 0 },
    { "fact() { if [ $1 -le 1 ]; then echo 1; else echo $(( $1 * $(fact $(($1-1))) )); fi; }; "
      "fact 5", "120\n", 0 },
    { "f() { echo in-pipe; }; f | cat; type f", "in-pipe\nf is a function\n", 0 },
    /* substitutions, arithmetic */
    { "echo $(echo a b) \"$(echo 'c  d')\" `echo back`", "a b c  d back\n", 0 },
    { "Y=1; Z=$(echo $Y; Y=2); echo $Z $Y; X=$(false); echo $?", "1 1\n1\n", 0 },
    { "x=5; echo $((x+1)) $((x*2)) $((x+=2)) $x $((7/2)) $((7%3)) $((1<2?10:20)) $((0x10))",
      "6 10 7 7 3 1 10 16\n", 0 },
    { "echo $((1/0))", "sh: arithmetic: division by zero\n", 1 },
    /* test, read, eval, . */
    { "[ -d / ] && [ ! -e /nope ] && [ 2 -gt 1 -a x = x ] && test -n a && echo ok", "ok\n", 0 },
    { "[ x -eq 1 ]", "test: x: an integer is needed\n", 2 },
    { "echo 'one two three' | { read a b; echo \"$b|$a\"; }", "two three|one\n", 0 },
    { "while read l; do echo \"<$l>\"; done <<E\nl1\n  l2\nE", "<l1>\n<l2>\n", 0 },
    { "cat <<E | while read x; do echo got $x; done\nm1\nm2\nE", "got m1\ngot m2\n", 0 },
    { "eval 'V=1; echo $V'; echo 'echo sourced $1; W=2' > s.sh; . ./s.sh arg; echo $W",
      "1\nsourced arg\n2\n", 0 },
    { "set -- a b c; shift; echo $@; shift 2; echo $#", "b c\n0\n", 0 },
    /* groups, subshells, set -e, exec */
    { "{ echo a; echo b; } > g.txt; cat g.txt; X=1; (X=2; echo $X; cd /); echo $X; pwd",
      "a\nb\n2\n1\n/tmp/shtest\n", 0 },
    { "for i in 1 2; do echo $i; done | cat", "1\n2\n", 0 },
    { "set -e; false || echo rescued; if false; then :; fi; echo alive; false; echo no",
      "rescued\nalive\n", 1 },
    { "set -e; (false; echo a) || echo b; if (false; true); then echo c; fi; ! (exit 3); (exit 4); echo no",
      "a\nc\n", 4 },
    { "exec > e.txt; echo hidden; exec >&2; cat e.txt", "hidden\n", 0 },
    /* #!: posix_spawn starts the interpreter, the shell runs a file without one */
    { "echo '#!/bin/sh' > sc.sh; echo 'echo script $0 $1 $#' >> sc.sh; chmod 755 sc.sh; ./sc.sh x y",
      "script /tmp/shtest/sc.sh x 2\n", 0 },
    { "echo 'echo plain $1' > ns.sh; chmod 755 ns.sh; ./ns.sh q", "plain q\n", 0 },
    /* the text tools (S5), in pipelines */
    { "printf 'b 2\\na 10\\nc 1\\na 2\\n' > k.txt; sort k.txt | head -n 2; sort -k2n k.txt | tail -1; "
      "sort -u -k1,1 k.txt | wc -l", "a 10\na 2\na 10\n3\n", 0 },
    { "grep -n 'a' k.txt; grep -c -v a k.txt; grep -E '^(b|c) ' k.txt | cut -d' ' -f1 | tr '\\n' ,",
      "2:a 10\n4:a 2\n2\nb,c,", 0 },
    { "grep -c '' k.txt > k.n; wc -l < k.txt | tr -d ' ' | cmp - k.n && echo all; printf 'x\\n\\n' | grep -c -x ''; echo q | grep -E ''", "all\n1\nq\n", 0 },
    { "mkdir pd; printf '#!/bin/sh\necho from pd\n' > pd/pdcmd; chmod 755 pd/pdcmd; PATH=$PWD/pd pdcmd; (PATH=$PWD/pd exec pdcmd); "
      "PATH=/nowhere echo built-in; pdcmd 2> /dev/null; echo $?", "from pd\nfrom pd\nbuilt-in\n127\n", 0 },
    { "id -u root; id -un root; id -g jack; id -gn jack; id -Gn jack | cut -d' ' -f1,2; [ $(id -u) = $(id -u $(id -un)) ] && echo me; "
      "id nosuchuser 2>&1; echo $?; id root", "0\nroot\n100\nusers\nusers wheel\nme\nid: nosuchuser: no such user\n1\n"
      "uid=0(root) gid=0(root) groups=0(root)\n", 0 },
    { "nosuch 2> /dev/null; echo $?; X=$(nosuch 2>&1); echo \"<$X>\"; nosuch 2>&1 | cat; nosuch > n.out 2>&1; cat n.out; nosuch 2>&-; echo $?",
      "127\n<nosuch: command not found>\nnosuch: command not found\nnosuch: command not found\n127\n", 0 },
    { "grep -q zzz k.txt; echo $?; grep -w -o '[0-9]*' k.txt | sort -n | uniq -c | head -1",
      "1\n      1 1\n", 0 },
    { "sed -n '2,3p' k.txt; sed 's/\\([a-z]\\) \\([0-9]*\\)/\\2-\\1/;3q' k.txt; sed -E '/^a/d;s/ +/:/' k.txt",
      "a 10\nc 1\n2-b\n10-a\n1-c\nb:2\nc:1\n", 0 },
    { "cp k.txt e.txt; sed -i '1d;$s/2/two/' e.txt; cat e.txt", "a 10\nc 1\na two\n", 0 },
    { "seq 3 | xargs -n1 echo n; seq -s+ 4 | tee t.txt | cut -c3-; cat t.txt | wc -c; seq 10 | nl | tail -n 1",
      "n 1\nn 2\nn 3\n2+3+4\n8\n    10\t10\n", 0 },
    { "echo 'Hello, World' | tr a-z A-Z | tr -d , | tr -s L", "HELO WORLD\n", 0 },
    { "seq 5 | sed -n '$!{h;d};x;G;p' ; printf 'x\\ny\\n' | sed '1!G;h;$!d'", "4\n5\ny\nx\n", 0 },
    /* file and system tools (S6) */
    { "mkdir -p ft/sub; echo hi > ft/a.txt; echo c > ft/sub/b.c; : > ft/e; "
      "find ft | sort; find ft -name '*.c'; find ft -type f -empty; find ft -name '*.txt' -exec cat {} ';'",
      "ft\nft/a.txt\nft/e\nft/sub\nft/sub/b.c\nft/sub/b.c\nft/e\nhi\n", 0 },
    { "ls ft; ls ft/a.txt ft/sub; ls -d ft", "a.txt\ne\nsub\nft/a.txt\n\nft/sub:\nb.c\nft\n", 0 },
    { "seq 6 > d1; seq 6 | sed 's/^4$/four/' > d2; diff d1 d2; echo $?; diff -u d1 d2 | tail -n +3; cmp d1 d1 && echo same",
      "4c4\n< 4\n---\n> four\n1\n@@ -1,6 +1,6 @@\n 1\n 2\n 3\n-4\n+four\n 5\n 6\nsame\n", 0 },
    { "tar czf ft.tgz ft && rm -r ft && tar tzf ft.tgz | sort | head -3 && tar xzf ft.tgz && cat ft/sub/b.c",
      "ft/\nft/a.txt\nft/e\nc\n", 0 },
    /* archives: names like options, names that are not there, damage past
       the last file, a name through a link (the archive's, or kept) */
    { "mkdir ar; cd ar; echo dash > ./-f; tar cf a.tar -- -f && rm ./-f && tar xf a.tar -- -f && cat ./-f; "
      "tar xf a.tar nosuch 2>/dev/null; echo $?; tar czf a.tgz -- -f; "
      "(head -c $(($(stat -c %s a.tgz)-8)) a.tgz; printf 12345678) > b.tgz; tar tzf b.tgz 2>/dev/null; echo $?; "
      "zip -q a.zip -- -f; unzip -q -o a.zip nosuch 2>/dev/null; echo $?; "
      "mkdir out; ln -s out x; tar cf l.tar x; echo x | cpio -o > l.cpio 2>/dev/null; rm x; mkdir x; echo evil > x/f; tar cf f.tar x/f; "
      "echo x/f | cpio -o > f.cpio 2>/dev/null; rm -r x; (head -c 512 l.tar; cat f.tar) > e.tar; (head -c 81 l.cpio; cat f.cpio) > e.cpio; "
      "for c in 'tar xf e.tar' 'tar xkf e.tar' 'cpio -iu' 'cpio -i'; do $c < e.cpio 2>/dev/null; echo $? $(ls out); done; cd ..; rm -r ar",
      "dash\n2\n-f\n2\n11\n2\n2\n1\n1\n", 0 },
    { "mkdir -p s/d; echo x > s/d/f; chmod 4751 s/d/f; chown 1000:1000 s s/d s/d/f 2>/dev/null; chmod 4751 s/d/f; chmod 550 s/d; "
      "stat -c '%u %g %a %n' s s/d s/d/f > want; tar cf s.tar s; chmod 700 s/d; rm -r s; tar xf s.tar; stat -c '%u %g %a %n' s s/d s/d/f | cmp - want && "
      "grep -c '550 s/d$' want; chmod 700 s/d; rm -r s s.tar want", "1\n", 0 },
    { "curl -s 'localhost:1/?to=http://example.org/x'; echo $?", "7\n", 0 },      /* not that address's "http" */
    { "gzip -k d1 && zcat d1.gz | wc -l && gunzip -c d1.gz | cmp - d1 && echo gz-ok", "6\ngz-ok\n", 0 },
    { "gunzip -c d1.gz | cmp - d1 && echo stdin-ok; ls -l - 2>&1 | cut -d: -f2-", "stdin-ok\n -: No such file or directory\n", 0 },
    /* build tools: patch, install, awk; bzip2 and xz */
    { "bzip2 -k d1 && bzcat d1.bz2 | cmp - d1 && bunzip2 -c < d1.bz2 | tail -1; head -c 20 d1.bz2 | bzip2 -t 2>/dev/null; echo $?; "
      "tar cjf ft.tbz ft && tar tf ft.tbz | wc -l",
      "6\n1\n5\n", 0 },
    { "printf '\\375\\067\\172\\130\\132\\000\\000\\004\\346\\326\\264\\106\\002\\000\\041\\001\\034\\000\\000\\000\\020\\317\\130\\314\\340\\047\\377\\000\\161\\135\\000\\070\\013\\102\\042\\377\\110\\066\\267\\350\\375\\337\\277\\301\\261\\164\\343\\250\\017\\150\\131\\055\\004\\003\\371\\362\\042\\106\\226\\331\\042\\042\\151\\367\\341\\116\\314\\014\\203\\253\\171\\155\\214\\300\\016\\306\\016\\145\\217\\240\\316\\376\\246\\306\\373\\047\\213\\277\\131\\145\\134\\361\\062\\213\\262\\265\\047\\330\\013\\217\\073\\101\\135\\176\\100\\215\\224\\220\\111\\257\\357\\127\\265\\355\\377\\134\\274\\311\\335\\247\\071\\034\\175\\122\\062\\264\\057\\021\\074\\212\\335\\274\\264\\216\\140\\305\\331\\042\\216\\375\\111\\330\\120\\000\\000\\000\\000\\000\\053\\170\\135\\166\\017\\200\\310\\267\\000\\001\\215\\001\\200\\120\\000\\000\\340\\142\\376\\335\\261\\304\\147\\373\\002\\000\\000\\000\\000\\004\\131\\132'"
      " > p.txz; tar tf p.txz; tar xf p.txz --strip-components=1 && cat f; xzcat p.txz | wc -c; rm f; "
      "head -c 100 p.txz | xz -t 2>/dev/null; echo $?",
      "p-1.0/\np-1.0/f\nhi\n10240\n1\n", 0 },
    /* GNU tar, given a file twice: the second is a hard link to itself */
    { "printf '\\375\\067\\172\\130\\132\\000\\000\\001\\151\\042\\336\\066\\003\\300\\155\\200\\120\\041\\001\\000\\000\\000\\000\\000\\053\\245\\036\\030\\340\\047\\377\\000\\145\\135\\000\\063\\000\\063\\120\\030\\150\\211\\254\\005\\165\\207\\221\\255\\053\\207\\347\\154\\140\\265\\041\\036\\204\\132\\364\\326\\044\\136\\110\\271\\150\\040\\210\\222\\100\\157\\055\\150\\071\\224\\124\\112\\354\\372\\346\\072\\355\\066\\126\\217\\341\\055\\375\\367\\154\\363\\267\\142\\256\\234\\335\\332\\047\\355\\322\\045\\056\\315\\307\\254\\112\\230\\177\\115\\200\\015\\234\\300\\061\\243\\353\\300\\240\\343\\142\\257\\027\\046\\154\\213\\214\\014\\352\\251\\017\\274\\366\\312\\276\\241\\277\\140\\000\\000\\000\\000\\126\\014\\300\\014\\000\\001\\201\\001\\200\\120\\000\\000\\233\\242\\074\\252\\076\\060\\015\\213\\002\\000\\000\\000\\000\\001\\131\\132'"
      " > twice.txz; tar xf twice.txz && cat f; rm f twice.txz", "twice\n", 0 },
    /* building programs: leptos-cc (TinyCC), ar, pkg-config. A shared
       library loaded by its path, archives in either order, LeptOS's
       libraries without -l; what SDL 2's and <libgen.h>'s users write. */
    { "mkdir -p cc/bin cc/lib; cd cc; echo '#include <zlib.h>\nint zv(void) { return zlibVersion()[0]; }' > zv.c; "
      "echo 'int zv(void); int seen = 7; int greet(void) { return zv() + seen; }' > greet.c; "
      "echo '#include <stdio.h>\nextern int seen; int greet(void); int (*volatile fp)(void) = greet;\n"
      "int main(void) { int a = fp(); seen = 1; printf(\"%d %d %d\\n\", a, greet(), fp == greet); return 3; }' > main.c; "
      "echo '#include <dlfcn.h>\n#include <stdio.h>\nint main(void) { void *h = dlopen(\"lib/libgreet.so\", RTLD_NOW);\n"
      "int (*f)(void) = h ? (int (*)(void))dlsym(h, \"greet\") : 0; if (!f) puts(dlerror()); else printf(\"%d\\n\", f()); return 3; }' > dl.c; "
      "leptos-cc -shared -o lib/libgreet.so greet.c zv.c && leptos-cc -O2 -Wall -o bin/dyn dl.c && bin/dyn; echo $?; "
      "leptos-cc -c greet.c zv.c && ar rcs libg.a greet.o && ar rcs libzv.a zv.o && ranlib libg.a && ar t libg.a; "
      "cc -o arch main.c -Wl,--start-group libzv.a libg.a -Wl,--end-group && ./arch; echo $?; "
      "leptos-cc -o none main.c 2> /dev/null; echo $?; ls; cd ..; rm -r cc",
      "56\n3\ngreet.o\n56 50 1\n3\n1\narch\nbin\ndl.c\ngreet.c\ngreet.o\nlib\nlibg.a\nlibzv.a\nmain.c\nzv.c\nzv.o\n", 0 },
    { "pkg-config --cflags --libs sdl2 zlib; pkg-config --exists 'zlib >= 9'; echo $?; mkdir cc; cd cc; "
      "echo '#define _GNU_SOURCE\n#include <libgen.h>\n#include <math.h>\n#include <pthread.h>\n#include <stdio.h>\n#include <string.h>\n#include <SDL.h>\n"
      "static __thread int t = 5; static void *th(void *p) { t++; *(int *)p = t; return 0; }\n"
      "int main(int c, char **v) { pthread_t h; int r; char a[] = \"/x/y.c/\", b[] = \"/x/y.c/\"; pthread_create(&h, 0, th, &r); pthread_join(h, 0);\n"
      "printf(\"%s %s %d %d %.3f %d\\n\", basename(a), dirname(b), r, t, sqrt(c + 1), SDL_Init(0)); return 0; }' > s.c; "
      "leptos-cc -MMD -MP `pkg-config --cflags sdl2` -c s.c -o s.o && leptos-cc -o s s.o -lm -lpthread && ./s; head -1 s.d; cd ..; rm -r cc",
      "-D_REENTRANT -I/usr/include/SDL2 -lSDL2 -lz\n1\ny.c /x 6 5 1.414 0\ns.o: \\\n", 0 },
    { "printf abc > s1; sha256sum s1 | tee s.sum; sha256sum < s1 | cut -c1-8,65-; sha256sum -c s.sum; echo x >> s1; sha256sum -c s.sum 2> /dev/null; echo $?; rm s1 s.sum",
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  s1\nba7816bf  -\ns1: OK\ns1: FAILED\n1\n", 0 },
    /* devkit: a DevKit of one port that builds, made here; the port is
       built, signed with a key made and trusted for it, installed, run;
       one that names a pack outside its folder is left out */
    { "mkdir -p dk/r/ports/hi dk/r/ports/no dk/r/ports/bad; cd dk/r; "
      "echo '#include <stdio.h>\nint main(void) { puts(\"hi from a port\"); return 0; }' > ports/hi/hi.c; "
      "echo 'set -e; leptos-cc -o hi hi.c; strip hi; mkpack hi.lapp manifest.json bin/shhi=hi' > ports/hi/build-leptos.sh; "
      "echo '{ \"format\": 1, \"name\": \"shhi\", \"version\": \"1.5\", \"title\": \"Hi\", \"type\": \"native-app\", \"description\": \"d\", \"company\": \"c\", \"entry\": { \"exec\": \"bin/shhi\", \"args\": [] }, "
      "\"files\": [ { \"path\": \"bin/shhi\", \"mode\": \"0755\", \"uid\": 0, \"gid\": 0 } ], \"permissions\": [], \"needs\": [] }' > ports/hi/manifest.json; "
      "echo '{ \"format\": 1, \"title\": \"Hi\", \"description\": \"Says hi.\", \"gives\": \"pack\", \"on_leptos\": true, \"build\": [\"sh\", \"build-leptos.sh\"], \"pack\": \"hi.lapp\" }' > ports/hi/leptos.json; "
      "echo '{ \"format\": 1, \"title\": \"No\", \"on_leptos\": false, \"why\": \"It is C++.\" }' > ports/no/leptos.json; "
      "echo '{ \"format\": 1, \"on_leptos\": true, \"build\": [\"true\"], \"pack\": \"../x.lapp\" }' > ports/bad/leptos.json; "
      "(git init . && git config user.name t && git config user.email t@localhost && git add . && git commit -m one && git tag 2027.1 && git tag 2999.1) > /dev/null 2>&1; "
      "cd ..; export HOME=$PWD DEVKIT_HOME=$PWD/c; devkit build hi 2>&1; devkit --as-root update $PWD/r 2> /dev/null | sed \"s|$PWD||; s/LeptOS .*/LeptOS/\"; "
      "devkit --as-root install hi > log 2>&1; echo $?; /apps/shhi/bin/shhi; devkit list -a 2> /dev/null | sed 1d; devkit list 2>&1 > /dev/null; "
      "devkit --as-root build no 2>&1 | tail -1; pkg remove shhi > /dev/null; rm /etc/pkg/keys/local-root.pub; cd ..; rm -r dk",
      "devkit: not as root: it runs other people's build scripts. Installing asks for root by itself\n"
      "devkit: cloning /r\ndevkit: /c is at 2027.1, for LeptOS\n0\nhi from a port\n"
      "  hi             1.5       installed     Says hi.\nNot on LeptOS:\n  no             It is C++.\n"
      "devkit: ports/bad: its leptos.json is wrong (pack)\ndevkit: no: does not build on LeptOS. It is C++.\n", 0 },
    /* Which manifest is a port's: the one named as its pack, or else any
       (as hi's above); none here is no error */
    { "mkdir -p dk/c/.git dk/c/ports/one/app dk/c/ports/two dk/c/ports/three; cd dk; export HOME=$PWD DEVKIT_HOME=$PWD/c; "
      "for p in one two three; do echo '{ \"format\": 1, \"description\": \"d\", \"on_leptos\": true, \"build\": [\"true\"], \"pack\": \"'$p'.lapp\" }' > c/ports/$p/leptos.json; done; "
      "echo '{ \"name\": \"dkfirst\", \"version\": \"1.1\" }' > c/ports/one/app/manifest.json; echo '{ \"name\": \"two\", \"version\": \"2.2\" }' > c/ports/two/two.json; "
      "echo '{ \"name\": \"two-tests\", \"version\": \"9.9\" }' > c/ports/two/manifest.json; "
      "devkit list 2>&1 | sed 1d | tr -s ' '; cd ..; rm -r dk",
      " one 1.1 d\n three d\n two 2.2 d\n", 0 },
    /* ... and --system: the same port into /usr/local, built for that
       place; a changed file in etc stays; somebody else's file is not
       written over; remove leaves nothing of its own */
    { "mkdir -p dk/c/.git dk/c/ports/hi; cd dk; export HOME=$PWD DEVKIT_HOME=$PWD/c; cd c/ports/hi; "
      "echo '#include <stdio.h>\nint main(void) { puts(P); return 0; }' > hi.c; echo one > hi.conf; "
      "echo 'set -e; leptos-cc -DP=\"\\\"${PREFIX:-/apps/shhi}\\\"\" -o hi hi.c; mkpack hi.lapp manifest.json bin/shhi=hi etc/shhi.conf=hi.conf' > build-leptos.sh; "
      "echo '{ \"format\": 1, \"name\": \"shhi\", \"version\": \"1.5\", \"title\": \"Hi\", \"type\": \"native-app\", \"description\": \"d\", \"company\": \"c\", \"entry\": { \"exec\": \"bin/shhi\", \"args\": [] }, "
      "\"files\": [ { \"path\": \"bin/shhi\", \"mode\": \"0755\", \"uid\": 0, \"gid\": 0 }, { \"path\": \"etc/shhi.conf\", \"mode\": \"0644\", \"uid\": 0, \"gid\": 0 } ], \"permissions\": [], \"needs\": [] }' > manifest.json; "
      "echo '{ \"format\": 1, \"title\": \"Hi\", \"description\": \"Says hi.\", \"gives\": \"pack\", \"on_leptos\": true, \"prefix\": true, \"build\": [\"sh\", \"build-leptos.sh\"], \"pack\": \"hi.lapp\" }' > leptos.json; "
      "L=/usr/local; D='devkit --as-root'; mkdir -p $L/bin; echo theirs > $L/bin/shhi; $D install --system hi > log 2>&1; echo $?; cat $L/bin/shhi; rm $L/bin/shhi; "
      "$D install --system hi > log 2>&1; echo $?; $L/bin/shhi; devkit list | sed 1d; ls *.lapp* /apps | grep -e lapp -e shhi; "
      "echo mine >> $L/etc/shhi.conf; echo two > hi.conf; $D build --system hi > log 2>&1; $D install --system hi > log 2>&1; cat $L/etc/shhi.conf*; "
      "devkit remove hi 2>&1; ls $L/etc $L/bin/shhi /var/lib/devkit 2>&1; devkit remove hi 2>&1; rm -r $L/etc; cd ../../../..; rm -r dk",
      "1\ntheirs\n0\n/usr/local\n  hi             1.5       in /usr/local Says hi.\nhi.lapp.local\none\nmine\ntwo\n"
      "hi: removing from /usr/local (as root)\ndevkit: /usr/local/etc/shhi.conf: was changed, and stays\nhi: removed\n"
      "ls: /usr/local/bin/shhi: No such file or directory\n/usr/local/etc:\nshhi.conf\n\n/var/lib/devkit:\n"
      "devkit: hi: is not in /usr/local (an app is removed with the App Manager, or sudo pkg remove)\n", 0 },
    /* exit and atexit are the C library's, in a program and with -run */
    { "mkdir cc; cd cc; echo '#include <stdio.h>\n#include <stdlib.h>\nstatic void bye(void) { puts(\"bye\"); } int main(void) { atexit(bye); exit(6); }' > e.c; "
      "tcc -o e e.c && ./e; echo $?; leptos-cc -o f e.c && ./f; echo $?; tcc -run e.c; echo $?; cd ..; rm -r cc",
      "bye\n6\nbye\n6\nbye\n6\n", 0 },
    /* htons and htonl, which GCC has built in and TinyCC gets from libtcc1.a;
       their declarations stay out of assembler files */
    { "mkdir cc; cd cc; echo '#include <arpa/inet.h>\n#include <stdio.h>\nint main(int c, char **v) { (void)v; printf(\"%x %x\\n\", htons(c), htonl(c)); return 0; }' > h.c; "
      "tcc -o h h.c && ./h; leptos-cc -c h.c && leptos-cc -o i h.o && ./i; "
      "echo '.globl seven\nseven: mov $7, %eax\nret' > s.S; echo 'int seven(void); int main(void) { return seven(); }' > m.c; tcc -o s s.S m.c && ./s; echo $?; cd ..; rm -r cc",
      "100 1000000\n100 1000000\n7\n", 0 },
    /* several programs, one after another, into (or from) one open file */
    { "( cat d1; cat d2 ) > z; cat d1 d2 | cmp - z && echo same; for i in 1 2 3; do ls d1; done > z; wc -l < z; "
      "find d1 d2 -exec basename {} ';' > z; cat z; { echo a; ls d1; echo b; ls d2; } > z; cat z; seq 3 | xargs -n1 basename > z; cat z; rm z",
      "same\n3\nd1\nd2\na\nd1\nb\nd2\n1\n2\n3\n", 0 },
    /* xargs: more words, and more bytes, than one command line holds */
    { "seq 200 | xargs echo | wc -l; seq 60 | sed 's/$/-a-word-of-some-hundred-letters-so-that-the-bytes-run-out-before-the-number-of-words-does-0123456789/' > x.txt; "
      "xargs echo < x.txt > y.txt; tr ' ' '\n' < y.txt | cmp - x.txt && echo same; [ $(wc -l < y.txt) -gt 1 ] && echo split; rm x.txt y.txt",
      "4\nsame\nsplit\n", 0 },
    /* more options than a command line holds, and one with quotes in it */
    { "mkdir cc; cd cc; seq 400 | sed 's/.*/-DA_LONG_NAME_&=&/' > list; "
      "echo '#include <stdio.h>\nint main(void) { printf(\"%d %s\\n\", A_LONG_NAME_1 + A_LONG_NAME_400, S); return 0; }' > l.c; "
      "leptos-cc @list '-DS=\"a \\\\ b\"' -o l l.c && ./l; ls /tmp | grep leptos-cc-; cd ..; rm -r cc",
      "401 a \\ b\n", 0 },
    /* strip, and a pack made here: its program still runs, mkpack finds
       the library it needs and refuses a manifest that is no JSON */
    { "mkdir cc; cd cc; echo '#include <stdio.h>\n#include <zlib.h>\nstatic __thread int t = 4; int main(void) { printf(\"%c %d\\n\", zlibVersion()[0], t); return 5; }' > m.c; "
      "leptos-cc -o m m.c && strip -o s m && ./s; echo $?; strip m && cmp m s && echo same; strip m.c 2>&1; "
      "echo '{ \"name\": \"shpack\", \"title\": \"T\", \"version\": \"1.0\", \"type\": \"native-app\", \"description\": \"d\", \"author\": \"a\", \"files\": [\"bin/shpack\"] }' > manifest.json; "
      "mkpack --strict p.lapp manifest.json bin/shpack=s 2> /dev/null; echo $?; unzip -p p.lapp bin/shpack | cmp - s && echo packed; "
      "echo '{' > bad.json; mkpack q.lapp bad.json 2> /dev/null; echo $?; cd ..; rm -r cc",
      "1 4\n5\nsame\nstrip: m.c: not a program or library (x86-64 ELF)\n0\npacked\n1\n", 0 },
    { "mkdir pt; cp d1 pt/f; seq 3 > pt/gone; mkdir pn; cp d2 pn/f; echo n > pn/new; diff -ruN pt pn > p.diff; "
      "cd pt; patch -p1 < ../p.diff && cat f new && ls; patch -p1 -N < ../p.diff > /dev/null; echo $?; "
      "rm -f *.rej *.orig; patch -R -s -p1 < ../p.diff && ls && cmp f ../d1; cd ..; rm -r pt pn",
      "patching file f\npatching file gone\npatching file new\n1\n2\n3\nfour\n5\n6\nn\nf\nnew\n1\nf\ngone\n", 0 },
    { "printf '%s\\n' '--- ../esc' '+++ ../esc' '@@ -0,0 +1 @@' '+x' | patch -p0 2>/dev/null; echo $?; ls ../esc 2>/dev/null",
      "1\n", 2 },
    { "install -D -m 640 d1 in/a/b && install -d -m 700 in/d && install -m u=rx d1 d2 in/d && stat -c '%a %n' in/a/b in/d in/d/d1 in/d/d2; rm -r in",
      "640 in/a/b\n700 in/d\n500 in/d/d1\n500 in/d/d2\n", 0 },
    { "awk '{ s += $1 } END { print s, NR }' d1; echo 'a:b c' | awk -F: '{ print $2; print toupper(substr($1, 1)) }'; "
      "awk 'BEGIN { printf \"%.3f %s\\n\", atan2(0, -1), length(\"h\\303\\251\"); \"echo sub\" | getline x; print x; print \"b\\na\" | \"sort\" }'",
      "21 6\nb c\nA\n3.142 2\nsub\na\nb\n", 0 },
    { "awk 'function f(n) { return n < 2 ? n : f(n-1) + f(n-2) } BEGIN { print f(15); while (i++ < 3) a[i] = i * i; "
      "for (k in a) t += a[k]; print t; z = \"queue\"; print gsub(/[aeiou]/, \"<&>\", z), z, match(\"xxabc\", /ab+/), RSTART }'; "
      "echo 'x=1;y=22' | awk 'BEGIN { RS = \";\"; FS = \"=\" } { gsub(/\\n/, \"\"); print $1, $2 + 0 }'",
      "610\n14\n4 q<u><e><u><e> 3 3\nx 1\ny 22\n", 0 },
    { "zip -q -r ft.zip ft && rm -r ft && unzip -q ft.zip && cat ft/a.txt && unzip -l ft.zip | tail -1",
      "hi\n        5                     5 files\n", 0 },
    { "basename /usr/lib/libz.so .so; dirname /usr/lib/x; which ls; env -i X=1 env; uname; date -u -d @0 +%Y; "
      "stat -c '%n %s %F' d1; true && ! false && echo tf",
      "libz\n/usr/lib\n/bin/ls\nX=1\nLeptOS\n1970\nd1 12 regular file\ntf\n", 0 },
    /* the computer's name, and back */
    { "O=$(hostname); [ $O = $(uname -n) ] && echo same; hostname Test-Rabbit2; hostname; uname -n; "
      "cat /etc/hostname; stat -c %a /etc/hostname; hostname $O; [ $(hostname) = $O ] && echo back",
      "same\nTest-Rabbit2\nTest-Rabbit2\nTest-Rabbit2\n644\nback\n", 0 },
    { "O=$(hostname); for n in -a a- a.b 'a b' a_b $(printf %064d 0); do hostname \"$n\" 2>/dev/null; echo $?; done; "
      "cp /etc/hostname h.bak; printf '# a comment\n\n  spaced \nother\n' > /etc/hostname; hostname; "
      "echo 'not a name' > /etc/hostname; hostname; rm /etc/hostname; hostname; cp h.bak /etc/hostname; "
      "rm h.bak; [ $(hostname) = $O ] && echo back",
      "2\n2\n2\n2\n2\n2\nspaced\nleptos\nleptos\nback\n", 0 },
    { "ps | head -1; ps | grep -c ' init$'; df / | head -1 | cut -c1-10; du -s ft | cut -f2",
      "  PID  PPID  PGID   SID USER     S     TIME NAME\n1\nFilesystem\nft\n", 0 },
    { "kill -l 15; kill -l 137; kill -s NOPE 1 2>/dev/null; echo $?; kill -0 999999 2>/dev/null; echo $?",
      "TERM\nKILL\n2\n1\n", 0 },
    { "trap 'echo bye' EXIT; echo hi", "hi\nbye\n", 0 },
    { "trap 'echo out' EXIT; exit 4", "out\n", 4 },
    { "trap 'echo got USR1' USR1; kill -USR1 $$; echo after; trap - USR1; trap", "got USR1\nafter\n", 0 },
    { "trap '' TERM; kill $$; echo alive", "alive\n", 0 },
    { "trap 'echo x' INT QUIT; trap; trap - INT; trap; trap 'echo y' NOPE 2>/dev/null; echo $?",
      "trap -- 'echo x' INT\ntrap -- 'echo x' QUIT\ntrap -- 'echo x' QUIT\n1\n", 0 },
    { "sleep 5 & kill %1; wait %1; echo $?; kill %1 2>/dev/null; echo $?", "143\n1\n", 0 },
    { "rm -r ft; ls -d ft", "ls: ft: No such file or directory\n", 2 },
    { "mkdir mv1; echo x > mv1/f; mv mv1/f mv1/g; ln -s g mv1/l; cat mv1/l; ls mv1; rm mv1/g mv1/l; rmdir mv1; ls -d mv1 2>/dev/null || echo gone",
      "x\ng\nl\ngone\n", 0 },
    { "seq 3 | less; whoami; sleep 0.1 && echo slept",
      "1\n2\n3\nroot\nslept\n", 0 },
    { "cat > wf.sh <<'EOF'\n#!/bin/sh\n# the most common words of a text, with their counts\ntop() {\n    tr -cs 'A-Za-z' '\\n' | tr A-Z a-z | grep -v '^$' | sort | uniq -c | sort -k1,1nr -k2 | head -n \"$1\"\n}\nn=0\nfor f in \"$@\"; do\n    [ -f \"$f\" ] || { echo \"$f: missing\" >&2; continue; }\n    n=$((n + 1))\ndone\ncase $n in 0) echo none; exit 1 ;; esac\ncat \"$@\" 2>/dev/null | top 2 | while read count word; do\n    printf '%-5s %s\\n' \"$word\" \"$count\"\ndone\nEOF\necho 'The cat and the dog. The end, and THE cat!' > wt.txt; chmod +x wf.sh; ./wf.sh wt.txt nope; echo $?; sh wf.sh; echo $?",
      "nope: missing\nthe   4\nand   2\n0\nnone\n1\n", 0 },
    { "set -- 'a b' c; IFS=,; echo \"$*\"; for x in $*; do echo \"<$x>\"; done; IFS=; echo \"$*\"; unset IFS; command -v cd ls nope; echo $?",
      "a b,c\n<a b>\n<c>\na bc\ncd\n/bin/ls\n1\n", 0 },
    /* times: touch, what keeps them, and make's rule by hand */
    { "touch -d @1000000000 t1; stat -c %Y t1; touch -r t1 t2; stat -c %Y t2; touch -c t-no; ls t-no 2>/dev/null; "
      "[ $(stat -c %Y t1) -lt $(date +%s) ] && touch t1 && [ t1 -nt t2 ] && [ ! t2 -nt t1 ] && echo newer; rm t1 t2",
      "1000000000\n1000000000\nnewer\n", 0 },
    { "TZ=UTC0 touch -t 202701311405.30 t1; TZ=UTC0 touch -d '2027-01-31 14:05:30' t2; stat -c %Y t1 t2; "
      "touch -d 2027-02-30 t1 2>/dev/null; echo $?; touch -t 13 t1 2>/dev/null; echo $?; rm t1 t2",
      "1801404330\n1801404330\n1\n1\n", 0 },
    { "mkdir -p td/s; echo a > td/f; echo b > td/s/g; touch -d @1000000000 td/f td/s/g td/s td; "
      "cp -r td te; [ te/f -nt td/f ] && echo new; rm -r te; cp -rp td te; stat -c %Y te te/f te/s te/s/g; "
      "install -p td/f ti; stat -c %Y ti; rm -r te ti",
      "new\n1000000000\n1000000000\n1000000000\n1000000000\n1000000000\n", 0 },
    { "tar cf td.tar td; mkdir tx; tar xf td.tar -C tx; stat -c %Y tx/td tx/td/f tx/td/s tx/td/s/g; "
      "tar xmf td.tar -C tx; [ tx/td/f -nt td/f ] && echo now; rm -r tx td.tar; "
      "zip -q -r td.zip td; unzip -q td.zip -d tx; stat -c %Y tx/td tx/td/f tx/td/s tx/td/s/g; rm -r tx td td.zip",
      "1000000000\n1000000000\n1000000000\n1000000000\nnow\n1000000000\n1000000000\n1000000000\n1000000000\n", 0 },
    { "echo x > in.c; touch -d @1000000000 in.c; mk() { if [ ! -e out.o ] || [ in.c -nt out.o ]; then cp in.c out.o; echo built; else echo same; fi; }; "
      "mk; mk; sleep 1; echo y > in.c; touch -d @1000000001 out.o; mk; mk; find . -name 'in.c' -newer out.o | wc -l; rm in.c out.o",
      "built\nsame\nbuilt\nsame\n0\n", 0 },
    { "touch cm.txt; chmod 600 cm.txt; chmod go+r,u+x cm.txt; stat -c %a cm.txt; chmod a=rX cm.txt; stat -c %A cm.txt; chmod u=rw,g=u,o= cm.txt; stat -c %a cm.txt",
      "744\n-r-xr-xr-x\n660\n", 0 },
    /* assignments, statuses, subshells */
    { "X=1; X=2 eval 'echo $X'; echo $X; f() { echo $Y; }; Y=5 f; echo \"[$Y]\"; X=3 cd .; echo $X",
      "2\n2\n5\n[]\n2\n", 0 },
    { "set -- a 'b c'; x=\"$@\"; echo \"$x\"; x=$*; echo \"$x\"; a=1 b=$a; echo $a$b; a=2 c=$a sh -c 'echo $a$c' ",
      "a b c\na b c\n11\n22\n", 0 },
    { "sh -c 'trap \"echo bye \\$?\" EXIT; exit 3'; echo $?; sh -c 'set -e; trap \"echo out\" EXIT; false; echo no'; "
      "echo $?; sh -c 'trap \"echo t\" EXIT; echo ${nope:?gone}' 2>/dev/null; [ $? -ne 0 ] && echo failed",
      "bye 3\n3\nout\n1\nt\nfailed\n", 0 },
    { "false; (echo $?); false; echo $(echo $?); false; { echo $?; } | cat; [ \"$$\" = \"$(echo $$)\" ] && echo same; "
      "(exit 4); echo $?; f() { (return 5; echo no); echo $?; }; f",
      "1\n1\n1\nsame\n4\n5\n", 0 },
    { "(while :; do sleep 1; done) & kill $!; wait $!; echo $?; "
      "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do (exit $i) & p=\"$p $!\"; done; t=0; "
      "for q in $p; do wait $q; t=$((t+$?)); done; echo $t",
      "143\n210\n", 0 },
    /* where a word ends */
    { "echo $(case a in a) echo in;; esac) $(echo \")\" # a ) here\n) \"$(echo \"a)b\")\" ${nope-$(echo '}')}; "
      "echo \"${X:-\"d e\"}\" \"${X:-\\}}\" \"${X:-a}b}\"; set -- 1 2 3 4 5 6 7 8 9 A B; "
      "echo ${10} ${11} [$99999999999999999999]",
      "in ) a)b }\nd e } ab}\nA B [99999999999999999999]\n", 0 },
    { "p() { for a; do echo \"<$a>\"; done; }; p ${X-\"a b\" c}; Y=\"q  r\"; p ${Y+\"$Y\" z}; "
      "echo $((9223372036854775807 + 1)) $((-9223372036854775807 - 1))",
      "<a b>\n<c>\n<q  r>\n<z>\n-9223372036854775808 -9223372036854775808\n", 0 },
    /* deep calls, and too deep ones */
    { "f() { [ $1 -eq 0 ] || f $(($1-1)); }; f 150; echo $?; g() { g; }; g 2> g.txt; [ $? -ne 0 ] && uniq g.txt; rm g.txt",
      "0\nsh: g: functions nested too deep\n", 0 },
    /* a long here-document */
    { "s=$(seq 2000); cat <<E | wc -c | tr -d ' '\n$s\nE\ncat <<E | tail -n 1\n$s\nE\nread a <<E\n$s\nE\necho $a",
      "8893\n2000\n1\n", 0 },
    /* options, cd */
    { "printf 'false\\necho no\\n' > so.sh; sh -e so.sh; echo $?; sh -ec 'false; echo no'; echo $?; "
      "echo 'echo \"$1\"' | sh -s a; sh -c 'echo $0 $1' n m; sh -uc 'echo $nope; echo no' 2>/dev/null; "
      "[ $? -ne 0 ] && echo unset; sh -xc 'echo hi' 2>&1; set -u; echo \"${nope-ok}\"; rm so.sh",
      "1\n1\na\nn m\nunset\n+ echo hi\nhi\nok\n", 0 },
    /* sed -i */
    { "printf 'x\\n' > ra; chmod 640 ra; sed -i s/x/y/ ra; stat -c %a ra; cp ra rb; printf '1\\n2\\n3\\n' > ra; "
      "cp ra rb; sed -i 'n;d' ra rb; cat ra rb; sed -i.old s/1/9/ ra; head -n1 ra; cat ra.old; mkdir rd; "
      "sed -i s/a/b/ rd 2>/dev/null; [ $? -ne 0 ] && echo no; ls -A | grep -c '^r[ab]'; rm -r ra rb ra.old rd",
      "640\n1\n3\n1\n3\n9\n1\n3\nno\n3\n", 0 },
    /* what regular expressions people write */
    { "printf 'a\\tb\\n' | sed 's/\\t/TAB/'; printf 'a\\nb\\n' | sed 'N;s/[^\\n]*\\n//'; "
      "printf 'a.b\\n' | sed 's/\\./\\t/' | tr '\\t' T; printf 'a b\\n' | sed 'y/ /\\t/' | tr '\\t' T; "
      "printf 'one two\\n' | sed 's/\\w\\+/<&>/;s/\\bt/T/'; printf 'aab\\nb\\n' | sed 's/a\\?b/x/;s/a\\+x/y/' ",
      "aTABb\nb\naTb\naTb\n<one> Two\ny\nx\n", 0 },
    { "printf 'cat\\ndog\\ncow\\n' | grep 'cat\\|dog'; printf 'foo bar\\nfoobar\\n' | grep '\\<bar'; "
      "printf 'foo bar\\nfoobar\\n' | grep -E '\\bfoo\\b'; printf 'foo bar\\n' | grep -oE '\\w+'; "
      "printf 'a\\tb\\nasb\\n' | grep 'a\\sb' | wc -l | tr -d ' '; printf 'a|b\\na(b)\\n' | grep 'a|b\\|(b)'; "
      "printf 'a+b\\n' | grep 'a+b' ",
      "cat\ndog\nfoo bar\nfoo bar\nfoo\nbar\n1\na|b\na(b)\na+b\n", 0 },
    /* find */
    { "mkdir -p fd/keep fd/x; touch fd/keep/f fd/x/f; find fd -name keep -prune -o -type f -delete 2>/dev/null; "
      "echo $?; find fd -type f | sort; cd fd/x; for i in $(seq 150); do echo > a_name_of_some_length_$i; done; "
      "cd ../..; find fd -type f -exec ls {} + | wc -l | tr -d ' '; ln -s .. fd/x/up; "
      "find fd -follow -name keep 2>/dev/null; rm -r fd",
      "1\nfd/keep/f\nfd/x/f\n152\nfd/keep\n", 0 },
    /* xargs, tr */
    { "printf 'a\\0b c\\0' | xargs -0 -I{} echo '<{}>'; printf '\\0a\\0' | xargs -0 echo x; "
      "printf 'a,b' | xargs -d , -I{} echo '[{}]'; echo abc | tr 'abc' '[\\n*]' | wc -l | tr -d ' ' ",
      "<a>\n<b c>\nx  a\n[a]\n[b]\n4\n", 0 },
    /* a file that is the input and the output */
    { "printf 'b\\na\\n' > f1; sort -o f1 f1 nosuch 2>/dev/null; echo $?; cat f1; sort -o f1 f1; cat f1; "
      "cat f1 >> f1 2>/dev/null; echo $?; cat f1; grep a f1 f2 > f2 2>/dev/null; cat f2 | grep -c 'f1:a'; "
      "zip -q -r z.zip .; zip -q -r z.zip .; unzip -l z.zip | grep -c '  *z.zip'; rm f1 f2 z.zip",
      "2\nb\na\na\nb\n1\na\nb\n1\n1\n", 0 },
    /* errors are said and counted */
    { "mkdir ed; for t in \"sort ed\" \"uniq ed\" \"cut -c1 ed\" \"head ed\" \"nl ed\" \"wc ed\" \"sed p ed\" \"less ed\"; "
      "do $t > /dev/null 2>&1 && echo \"$t\"; done; grep -s x nosuch; echo $?; echo x > ed/f; mkfifo ed/p; "
      "ln -s . ed/l; grep -r x ed; echo $?; rm -r ed",
      "2\ned/f:x\n0\n", 0 },
    /* cp, mv, rm */
    { "mkdir cc; cd cc; echo a > c1; cp c1 c1 2>/dev/null; echo $?; cat c1; cp c1 . 2>/dev/null; cat c1; mv c1 c1 2>/dev/null; "
      "cat c1; mkdir cs; mv c1 cs; cp -r cs cs/in 2>/dev/null; echo $?; mv cs cs/in 2>/dev/null; echo $?; "
      "rm -rf cs/in; mkdir ct; cp -r cs/ ct; cp -r cs/ cu; ls ct cu; mv cs/ cv; ls -d c*; cd ..; rm -r cc",
      "1\na\na\na\n1\n1\nct:\ncs\n\ncu:\nc1\nct\ncu\ncv\n", 0 },
    { "mkdir ls; echo a > ls/f; ln -s f ls/l; ln -s nosuch ls/m; mkfifo ls/p; cp -r ls lt; "
      "ls -l lt | sed -n 's/.*-> //p'; [ -p lt/p ] && echo fifo; rm -r ls lt/; mkdir -p k/s; cd k/s; rm -r . 2>/dev/null; echo $?; "
      "cd ../..; ls -d k/s; rm -rf k nosuch; echo $?; rm nosuch 2>/dev/null; echo $?",
      "f\nnosuch\nfifo\n1\nk/s\n0\n1\n", 0 },
    /* mv to another volume, where there is one */
    { "mkdir -p mv1/e; echo b > mv1/e/f; chmod 640 mv1/e/f; chmod 750 mv1/e; touch -d @1000000000 mv1/e/f; T=./shmv; "
      "touch /mnt/data/shmv.t 2>/dev/null && rm /mnt/data/shmv.t && T=/mnt/data/shmv; mv mv1 $T; cat $T/e/f; "
      "stat -c '%a %Y' $T/e/f; stat -c %a $T/e; ls -d mv1 2>/dev/null; mv $T mv2; cat mv2/e/f; rm -r mv2",
      "b\n640 1000000000\n750\nb\n", 0 },
    /* --, -f, -m */
    { "touch ./-x; rm -- -x; mkdir -- -d; rmdir -- -d; echo a > ./-f; mv -- -f g; cp -- g ./-h; cat -- -h; "
      "chmod -- 600 -h; stat -c %a ./-h; mv -f g k; cp -f k ./-h; rm -- -h k; mkdir -m 700 m1; "
      "mkdir -m u=rwx,go= m2; mkdir -p -m 711 m3/y; stat -c %a m1 m2 m3/y; rm -r m1 m2 m3; ls -A | grep '^-' ",
      "a\n600\n700\n700\n711\n", 1 },
    /* numbers (signal 0 only asks) */
    { "kill -0 99999999999999999999 2>/dev/null; echo $?; sleep nan 2>/dev/null; echo $?; sleep infinity & kill $!; "
      "wait $!; echo $?",
      "1\n1\n143\n", 0 },
};

static int failures;

/* Run one script; its output into out. Returns the exit status. */
static int run(const char *script, char *out, size_t size)
{
    int pf[2];
    if (pipe(pf) < 0)
        return -1;
    fcntl(pf[0], F_SETFD, FD_CLOEXEC);
    fcntl(pf[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pf[1], 1);
    posix_spawn_file_actions_adddup2(&fa, pf[1], 2);
    char *argv[] = { "sh", "-c", (char *)script, NULL };
    pid_t pid;
    int err = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pf[1]);
    size_t got = 0;
    ssize_t r;
    while (!err && got + 1 < size && (r = read(pf[0], out + got, size - 1 - got)) > 0)
        got += (size_t)r;
    out[got] = '\0';
    close(pf[0]);
    int status = 0;
    if (err || waitpid(pid, &status, 0) != pid)
        return -1;
    return WEXITSTATUS(status);
}

int main(void)
{
    mkdir("/tmp/shtest", 0755);
    if (chdir("/tmp/shtest") != 0) {
        printf("FAILED: cannot work in /tmp/shtest (errno %d)\n", errno);
        return 1;
    }
    setenv("HOME", "/root", 1);
    unsetenv("GREETING");
    int n = (int)(sizeof cases / sizeof cases[0]);
    static char out[8192];
    for (int i = 0; i < n; i++) {
        int st = run(cases[i].script, out, sizeof out);
        if (st != cases[i].status || strcmp(out, cases[i].want)) {
            printf("FAILED: case %d: %s\n  status %d (want %d), output:\n%s--- wanted:\n%s---\n", i + 1,
                   cases[i].script, st, cases[i].status, out, cases[i].want);
            failures++;
        }
    }
    const char *made[] = { "a.txt", "b.txt", "c.c", "o.txt", "o3.txt", "empty.txt", "bg.txt",
                           "help.txt", "vars.txt", "s.sh", "g.txt", "e.txt", "sc.sh", "ns.sh",
                           "k.txt", "t.txt", "d1", "d2", "d1.gz", "ft.tgz", "ft.zip", "d1.bz2", "ft.tbz", "p.txz", "p.diff",
                           "wf.sh", "wt.txt", "cm.txt", "n.txt" };
    for (size_t i = 0; i < sizeof made / sizeof made[0]; i++)
        unlink(made[i]);
    chdir("/");
    rmdir("/tmp/shtest");
    if (failures) {
        printf("%d of %d shell check(s) FAILED\n", failures, n);
        return 1;
    }
    printf("all %d shell checks passed\n", n);
    return 0;
}
