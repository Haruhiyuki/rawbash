#!/usr/bin/env bash
# 每例在独立目录中运行；保留末尾换行、NUL 等字节，不使用命令替换比较输出。
set -euo pipefail

if (( $# != 3 )); then
    echo "用法: $0 <bash_win_bin> <ref_bash_bin> <test_probe_bin>" >&2
    exit 2
fi
resolve() {
    local p=$1
    if [[ $p != */* ]]; then p=$(command -v "$p"); fi
    (cd "$(dirname "$p")" && printf '%s/%s\n' "$PWD" "$(basename "$p")")
}
candidate=$(resolve "$1")
reference=$(resolve "$2")
probe=$(resolve "$3")
for bin in "$candidate" "$reference" "$probe"; do
    if [[ ! -x $bin ]]; then echo "不可执行: $bin" >&2; exit 2; fi
done
version=$("$reference" --version)
if [[ ! $version =~ GNU\ bash,\ version\ ([0-9]+)\. ]] || (( BASH_REMATCH[1] < 5 )); then
    echo "参考程序必须为 GNU Bash 5 或更高版本" >&2
    exit 2
fi
export LC_ALL=C.UTF-8
if [[ $(locale charmap 2>/dev/null) != UTF-8 ]]; then
    export LC_ALL=C
fi
root=$(mktemp -d "${TMPDIR:-/tmp}/bash-win-difftest.XXXXXXXX")
trap 'rm -rf -- "$root"' EXIT
mkdir "$root/home"
# 避免调用者的启动文件、SHELLOPTS、导出函数和变量污染结果。
env_common=(env -i "PATH=$PATH" "HOME=$root/home" "LC_ALL=$LC_ALL" "BW_TEST_PROBE=$probe")
limiter=()
if command -v timeout >/dev/null 2>&1; then
    limiter=(timeout -k 2 8)
elif command -v gtimeout >/dev/null 2>&1; then
    limiter=(gtimeout -k 2 8)
fi
pass=0 fail=0 declared=0 total=0
printf '参考: %s\n被测: %s\nlocale: %s\n' "${version%%$'\n'*}" "$candidate" "$LC_ALL"

run_one() {
    local bin=$1 side=$2 script=$3 dir=$4 code=0
    mkdir "$dir/$side"
    (cd "$dir/$side" && "${env_common[@]}" "${limiter[@]}" "$bin" -c "$script" difftest </dev/null) \
        >"$dir/$side.stdout" 2>"$dir/$side.stderr" || code=$?
    printf '%s\n' "$code" >"$dir/$side.status"
    # 仅去掉 GNU Bash 的定位前缀；诊断正文仍严格比较。
    LC_ALL=C sed -E 's/^difftest: line [0-9]+: //' "$dir/$side.stderr" >"$dir/$side.normalized"
}

show_bytes() {
    printf '    %s (%s bytes):\n' "$1" "$(wc -c < "$2" | tr -d ' ')"
    # 十六进制显示不会隐藏 NUL、CR、空输出或尾部换行。
    if [[ -s $2 ]]; then od -An -tx1c -v "$2" | sed 's/^/      /'; else echo '      <empty>'; fi
}

case_test() {
    local name=$1 script dir
    script=$(cat)
    total=$((total + 1))
    dir="$root/$total"
    mkdir "$dir"
    run_one "$reference" ref "$script" "$dir"
    run_one "$candidate" actual "$script" "$dir"
    if [[ $(cat "$dir/ref.status") != 124 && $(cat "$dir/actual.status") != 124 &&
          $(cat "$dir/ref.status") != 137 && $(cat "$dir/actual.status") != 137 ]] &&
       cmp -s "$dir/ref.stdout" "$dir/actual.stdout" &&
       cmp -s "$dir/ref.normalized" "$dir/actual.normalized" &&
       cmp -s "$dir/ref.status" "$dir/actual.status"; then
        echo "PASS $name"
        pass=$((pass + 1))
    else
        # 当前是 POSIX 主机差分；规格中的 Windows 专属差异不得用来掩盖主机失败。
        echo "FAIL $name (expected exit=$(cat "$dir/ref.status"), actual exit=$(cat "$dir/actual.status"))"
        show_bytes 'expected stdout' "$dir/ref.stdout"
        show_bytes 'actual stdout' "$dir/actual.stdout"
        show_bytes 'expected stderr' "$dir/ref.stderr"
        show_bytes 'actual stderr' "$dir/actual.stderr"
        fail=$((fail + 1))
    fi
}

case_test quotes <<'SCRIPT'
printf '<%s>\n' "a'b" 'a"b' a\ b "x\"y" 'literal $HOME'
SCRIPT
case_test ansi_c_quote <<'SCRIPT'
printf '%s' $'a\n\t\x41\r'
SCRIPT
case_test continuation <<'SCRIPT'
printf '%s\n' hel\
lo
SCRIPT
case_test explicit_empty <<'SCRIPT'
printf '<%s>\n' "" '' a""b
SCRIPT
case_test quoted_at_empty <<'SCRIPT'
set --
printf '%s\n' "$#"
"$BW_TEST_PROBE" --dump-args "$@"
SCRIPT
case_test quoted_at_many <<'SCRIPT'
set -- '' 'a b' c
"$BW_TEST_PROBE" --dump-args "$@"
SCRIPT
case_test native_argv <<'SCRIPT'
"$BW_TEST_PROBE" --dump-args "" "a b" 'c"d' 'tail\' /F /api/v1 中文 /dev/null
SCRIPT
case_test interleaved_expansion <<'SCRIPT'
i=0; printf '%s\n' "$((i+=1))${i}"
SCRIPT
case_test command_substitution <<'SCRIPT'
i=1; printf '<%s>\n' "$((i++))$(printf '%s\n\n' "$i")${i}"
SCRIPT
case_test default_parameter <<'SCRIPT'
unset v; printf '<%s>\n' "${v:-d}" "${v-d}"; v=; printf '<%s>\n' "${v:-d}" "${v-d}"
SCRIPT
case_test assignment_parameter <<'SCRIPT'
unset v; printf '%s:%s\n' "${v=d}" "$v"; v=; printf '%s:%s\n' "${v=d}" "$v"
SCRIPT
case_test assignment_colon <<'SCRIPT'
v=; printf '%s:%s\n' "${v:=d}" "$v"
SCRIPT
case_test alternative_parameter <<'SCRIPT'
unset v; printf '<%s>\n' "${v+a}" "${v:+a}"; v=; printf '<%s>\n' "${v+a}" "${v:+a}"; v=x; printf '<%s>\n' "${v+a}" "${v:+a}"
SCRIPT
case_test required_parameter <<'SCRIPT'
unset v; printf '%s\n' "${v?REQUIRED}"; echo unreachable
SCRIPT
case_test required_nonempty <<'SCRIPT'
v=; printf '%s\n' "${v:?REQUIRED}"; echo unreachable
SCRIPT
case_test trim_prefix <<'SCRIPT'
v=ab-ab-ab; printf '<%s>\n' "${v#a*-}" "${v##a*-}"
SCRIPT
case_test trim_suffix <<'SCRIPT'
v=ab-ab-ab; printf '<%s>\n' "${v%-*b}" "${v%%-*b}"
SCRIPT
case_test replacement <<'SCRIPT'
v=ab-ab-ab; printf '<%s>\n' "${v/ab/X}" "${v//ab/X}" "${v/#ab/X}" "${v/%ab/X}"
SCRIPT
case_test substring <<'SCRIPT'
v=abcdef; printf '<%s>\n' "${v:1:3}" "${v: -3}" "${v: -4:2}"
SCRIPT
case_test case_conversion <<'SCRIPT'
v=aBcD; printf '<%s>\n' "${v^}" "${v^^}" "${v,}" "${v,,}"
SCRIPT
case_test length <<'SCRIPT'
v=abcdef; printf '%s\n' "${#v}"
SCRIPT
case_test ifs_space <<'SCRIPT'
v='  a  b	 c  '; "$BW_TEST_PROBE" --dump-args $v "$v"
SCRIPT
case_test ifs_nonspace <<'SCRIPT'
IFS=:; v=':a::b:'; "$BW_TEST_PROBE" --dump-args $v
SCRIPT
case_test ifs_mixed <<'SCRIPT'
IFS=' :'; v=' a : : b '; "$BW_TEST_PROBE" --dump-args $v
SCRIPT
case_test brace_expansion <<'SCRIPT'
printf '%s\n' p{a,b}q {1..5..2}
SCRIPT
case_test glob <<'SCRIPT'
: >b.txt; : >a.txt; : >.hidden.txt; printf '%s\n' *.txt missing*
SCRIPT
case_test arithmetic_precedence <<'SCRIPT'
printf '%s\n' "$((2+3*4))" "$(((2+3)*4))" "$((2**3**2))"
SCRIPT
case_test arithmetic_increment <<'SCRIPT'
i=3; printf '%s:%s:%s\n' "$((i++))" "$((++i))" "$i"
SCRIPT
case_test arithmetic_command <<'SCRIPT'
i=0; ((i++)); printf '%s:%s\n' "$?" "$i"; ((i+=2)); printf '%s:%s\n' "$?" "$i"
SCRIPT
case_test arithmetic_ternary <<'SCRIPT'
x=0; printf '%s:%s\n' "$((1 ? (x=3) : (x=7)))" "$x"
SCRIPT
case_test arithmetic_bits <<'SCRIPT'
printf '%s\n' "$((5&3))" "$((5|2))" "$((5^3))" "$((2<<3))" "$((16>>2))" "$((~0))"
SCRIPT
case_test arithmetic_short_circuit <<'SCRIPT'
x=0; printf '%s:%s:%s\n' "$((0 && (x=2)))" "$((1 || (x=3)))" "$x"
SCRIPT
case_test arithmetic_bases <<'SCRIPT'
printf '%s\n' "$((0x10+2#1010+010))"
SCRIPT
case_test redir_join <<'SCRIPT'
{ printf 'out\n'; printf 'err\n' >&2; } >out 2>&1
"$BW_TEST_PROBE" --echo-stdin <out
SCRIPT
case_test redir_reverse <<'SCRIPT'
{ printf 'out\n'; printf 'err\n' >&2; } 2>&1 >out
"$BW_TEST_PROBE" --echo-stdin <out
SCRIPT
case_test dev_null <<'SCRIPT'
{ echo out; echo err >&2; } >/dev/null 2>&1; echo visible
SCRIPT
case_test high_fd <<'SCRIPT'
exec 3>out; printf '%s\n' fd >&3; exec 3>&-; "$BW_TEST_PROBE" --echo-stdin <out
SCRIPT
case_test heredoc_expand <<'SCRIPT'
v=value
"$BW_TEST_PROBE" --echo-stdin <<EOF2
$v $((2+3))
EOF2
SCRIPT
case_test heredoc_literal <<'SCRIPT'
v=value
"$BW_TEST_PROBE" --echo-stdin <<'EOF2'
$v $((2+3))
EOF2
SCRIPT
case_test heredoc_strip_tabs <<'SCRIPT'
"$BW_TEST_PROBE" --echo-stdin <<-EOF2
	tab
  space
	EOF2
SCRIPT
case_test heredoc_multiple <<'SCRIPT'
"$BW_TEST_PROBE" --echo-stdin <<FIRST <<SECOND
first
FIRST
second
SECOND
SCRIPT
case_test herestring <<'SCRIPT'
v='a b'; "$BW_TEST_PROBE" --echo-stdin <<<"$v"
SCRIPT
case_test three_stage_pipeline <<'SCRIPT'
printf 'a\nb\n' | "$BW_TEST_PROBE" --echo-stdin | "$BW_TEST_PROBE" --echo-stdin
SCRIPT
case_test pipeline_status <<'SCRIPT'
"$BW_TEST_PROBE" --exit-code 3 | "$BW_TEST_PROBE" --exit-code 7 | true
printf '%s\n' "$?" "${PIPESTATUS[@]}"
SCRIPT
case_test pipefail <<'SCRIPT'
set -o pipefail
false | "$BW_TEST_PROBE" --exit-code 7 | true
printf '%s\n' "$?" "${PIPESTATUS[@]}"
SCRIPT
case_test negated_pipeline <<'SCRIPT'
! true | true; printf '%s\n' "$?"; ! true | false; printf '%s\n' "$?"
SCRIPT
case_test early_close <<'SCRIPT'
"$BW_TEST_PROBE" --write-bytes 200000 65 | "$BW_TEST_PROBE" --early-close
SCRIPT
case_test if_elif_else <<'SCRIPT'
if false; then echo no; elif true; then echo yes; else echo no; fi
if false; then echo no; else echo else; fi
SCRIPT
case_test for_loop <<'SCRIPT'
for v in a 'b c' ''; do printf '<%s>\n' "$v"; done
SCRIPT
case_test for_arithmetic <<'SCRIPT'
for ((i=0;i<4;i++)); do if ((i==1)); then continue; fi; echo "$i"; done
SCRIPT
case_test while_until <<'SCRIPT'
i=0; while ((i<3)); do echo "$((++i))"; done
until ((i==0)); do echo "$((--i))"; done
SCRIPT
case_test break_nested <<'SCRIPT'
for a in 1 2; do for b in x y; do echo "$a$b"; break 2; done; done
SCRIPT
case_test case_break <<'SCRIPT'
case abc in a*) echo match;; *) echo no;; esac
SCRIPT
case_test case_fallthrough <<'SCRIPT'
case abc in a*) echo one;& z*) echo two;; *) echo no;; esac
SCRIPT
case_test case_retest <<'SCRIPT'
case abc in a*) echo one;;& z*) echo no;;& *c) echo two;; esac
SCRIPT
case_test and_or <<'SCRIPT'
false && echo no || echo yes; true || echo no; true && echo done
SCRIPT
case_test errexit_if <<'SCRIPT'
set -e; if false; then echo no; fi; echo survived
SCRIPT
case_test errexit_and_or <<'SCRIPT'
set -e; false && echo no; false || echo recovered; echo survived
SCRIPT
case_test errexit_negate <<'SCRIPT'
set -e; ! true; echo survived
SCRIPT
case_test errexit_exit <<'SCRIPT'
set -e; echo before; false; echo unreachable
SCRIPT
case_test nounset <<'SCRIPT'
set -u; unset v; echo "$v"; echo unreachable
SCRIPT
case_test recursive_function <<'SCRIPT'
f() { if (($1>0)); then echo "$1"; f "$(($1-1))"; fi; }; f 3
SCRIPT
case_test dynamic_scope <<'SCRIPT'
v=outer; g() { echo "$v"; v=changed; }; f() { local v=inner; g; echo "$v"; }; f; echo "$v"
SCRIPT
case_test indexed_array <<'SCRIPT'
a=(x 'y z' ''); a[5]=end; printf '<%s>\n' "${a[@]}"; printf '%s\n' "${#a[@]}" "${a[5]}"
SCRIPT
case_test associative_array <<'SCRIPT'
declare -A a; a[f]=first; a[g]='second value'; printf '%s\n' "${a[f]}" "${a[g]}" "${#a[@]}"
SCRIPT
case_test unset_element <<'SCRIPT'
a=(a b c); unset 'a[1]'; printf '<%s>\n' "${a[@]}"; printf '%s\n' "${!a[@]}"
SCRIPT
case_test declare_print <<'SCRIPT'
declare -a a=(one two); declare -p a
SCRIPT
case_test test_pattern <<'SCRIPT'
[[ abc == a* ]] && echo yes; [[ abc == "a*" ]] || echo literal
SCRIPT
case_test regex_rematch <<'SCRIPT'
if [[ abc123 =~ ^([a-z]+)([0-9]+)$ ]]; then printf '<%s>\n' "${BASH_REMATCH[@]}"; fi
SCRIPT
case_test test_builtin <<'SCRIPT'
test 3 -gt 2 && echo yes; [ -n 'a b' ] && echo nonempty; [ -e missing ] || echo missing
SCRIPT
case_test printf_reuse <<'SCRIPT'
printf '%s:%d\n' a 1 b 2 c 3
SCRIPT
case_test printf_assign <<'SCRIPT'
printf -v v '%s:%02d' abc 4; printf '<%s>\n' "$v"
SCRIPT
case_test read_cr <<'SCRIPT'
printf '  a\\b\r\n' >in; IFS= read -r v <in; printf '%s' "$v"
SCRIPT
case_test shift <<'SCRIPT'
set -- one 'two three' four; shift 2; printf '%s:%s\n' "$#" "$1"
SCRIPT
case_test eval <<'SCRIPT'
v=before; eval 'v=after; echo "$v"'; echo "$v"
SCRIPT
case_test source <<'SCRIPT'
printf 'v=from_source\n' >sub.sh; source ./sub.sh; echo "$v"
SCRIPT
case_test command_v <<'SCRIPT'
command -v printf
SCRIPT
case_test type_t <<'SCRIPT'
f() { :; }; type -t f; type -t printf
SCRIPT
case_test trap_exit <<'SCRIPT'
trap 'printf "exit:%s\n" "$?"' EXIT; echo body; exit 7
SCRIPT
case_test trap_err <<'SCRIPT'
trap 'printf "err:%s\n" "$?"' ERR; false; echo after
SCRIPT
case_test temporary_env <<'SCRIPT'
unset FOO; FOO=1 "$BW_TEST_PROBE" --dump-env FOO; "$BW_TEST_PROBE" --dump-env FOO; printf '<%s>\n' "${FOO-unset}"
SCRIPT
case_test binary_stream <<'SCRIPT'
printf 'A\000B\032C\r\n' | "$BW_TEST_PROBE" --echo-stdin
SCRIPT

case_test pipe_stderr <<'SCRIPT'
f() { printf 'out\n'; printf 'err\n' >&2; }
f 2>err |& { mapfile -t a; printf '<%s>\n' "${a[@]}"; }
test ! -s err
{ f; } >out |& { mapfile -t a; printf '%s\n' "${#a[@]}"; }
mapfile -t a <out; printf '<%s>\n' "${a[@]}"
SCRIPT
case_test mapfile_options <<'SCRIPT'
mapfile -t <<<$'one\n\nthree'
printf '<%s>\n' "${MAPFILE[@]}"
readarray -t -u 3 -d : -n 2 -s 1 -O 1 MAPFILE 3<<<'skip:a:b:tail'
printf '<%s>\n' "${MAPFILE[@]}"
printf 'x:y:z' >input
mapfile -d : a <input; printf '<%s>\n' "${a[@]}"
mapfile -t a </dev/null; echo "${#a[@]}"
SCRIPT
case_test getopts_options <<'SCRIPT'
set -- -ab -oarg -z -x
while getopts ':abo:x:' opt; do printf '%s:%s:%s\n' "$opt" "$OPTIND" "${OPTARG-unset}"; done
echo "$opt:$OPTIND"
OPTIND=1; getopts ab opt; echo "$opt:$OPTIND"
OPTIND=1; getopts 'v:' opt -v value -- rest; echo "$opt:$OPTIND:$OPTARG"
getopts 'v:' opt -v value -- rest; echo "$?:$opt:$OPTIND"
OPTIND=1; OPTERR=0; getopts x opt -z; echo "$opt:$OPTIND:${OPTARG-unset}"
OPTIND=1; OPTERR=1; getopts x: opt -z -x; echo "$opt:$OPTIND:${OPTARG-unset}"
getopts x: opt -z -x; echo "$opt:$OPTIND:${OPTARG-unset}"
SCRIPT
case_test getopts_local_cursor <<'SCRIPT'
set -- -ab
OPTIND=1; getopts ab opt; echo "$opt:$OPTIND"
f() { local OPTIND=1; getopts xy inner -xy; echo "$inner:$OPTIND"; }
f; getopts ab opt; echo "$opt:$OPTIND"
SCRIPT
case_test dirstack_mutation <<'SCRIPT'
mkdir a b
HOME=$PWD
base=$PWD
pushd a >/dev/null
DIRSTACK[1]=$base/b
dirs +1
popd
test "$PWD" = "$base/b" && echo changed
SCRIPT
case_test directory_stack <<'SCRIPT'
mkdir a b
HOME=$PWD
dirs -c; pushd a; pushd ../b; dirs -v; dirs +1; dirs -0
pushd; pushd +2; popd -n +1; dirs -p
pushd -n extra; dirs -v; popd -n; dirs
test "${DIRSTACK[0]}" = "$PWD" && echo synced
dirs -c; dirs
SCRIPT
case_test mapfile_sparse_origin <<'SCRIPT'
a=([0]=old [3]=keep [5]=tail)
mapfile -t -O 1 a <<<$'one\ntwo'
printf '<%s>\n' "${a[@]}"
SCRIPT
case_test read_regular_file_timeout <<'SCRIPT'
printf '%0100000d\n' 0 > big
read -r -t 0.001 x <big && echo "${#x}"
SCRIPT
case_test read_timeout <<'SCRIPT'
(printf partial; "$BW_TEST_PROBE" --sleep-ms 200) | { read -r -t 0.05 x; printf '%s:<%s>\n' "$?" "$x"; }
"$BW_TEST_PROBE" --sleep-ms 200 | { read -t 0.05 x; printf '%s:<%s>\n' "$?" "$x"; }
"$BW_TEST_PROBE" --sleep-ms 200 | { x=unchanged; read -t 0 x; echo "$?:$x"; }
x=unchanged; read -t 0 x <<<ready; echo "$?:$x"
read -t 1 x <<<ready; echo "$?:$x"
SCRIPT
case_test printf_shell_quote <<'SCRIPT'
for original in '' 'safe_@%+=:./-' 'space and $!' $'quote\'' $'a\a\b\e\f\n\r\t\v\001\177'; do
    printf '%q\n' "$original"
    eval "v=$(printf '%q' "$original")"
    test "$v" = "$original" || exit 1
done
# 逗号的转义形式可能随 GNU Bash 版本变化，验证求值结果。
original='a,b'; eval "v=$(printf '%q' "$original")"; test "$v" = "$original"
SCRIPT

case_test logical_continuations <<'SCRIPT'
a\
b=ok
i\
f true &\
& [[ abc =\
~ ^a ]]; th\
en echo "$a\
b" "$((1+2)\
)"; fi
f(\
) { echo joined; }
f
IFS= read -r x <<-E
	a\
	b
E
printf '<%s>\n' "$x"
false
\
echo "$?"
SCRIPT

printf 'TOTAL=%d PASS=%d DECLARED_DIFF=%d FAIL=%d\n' "$total" "$pass" "$declared" "$fail"
(( fail == 0 ))
