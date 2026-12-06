#include "builtins/bw_builtins.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)) {fprintf(stderr,"失败: %s:%d: %s\n",__FILE__,__LINE__,#c);exit(1);}} while(0)
static void capture(BwShell *sh,const char *script,const char *expected,int status)
{
    BwFd *r=NULL,*w=NULL;CHECK(bw_fd_pipe(&r,&w,NULL));
    BwFd *old=bw_fd_retain(bw_ctx_get_fd(sh,1));
    bw_ctx_set_fd(sh,1,w);bw_fd_release(w);
    BwExecResult result=bw_shell_eval(sh,script,strlen(script),"test");
    bw_ctx_set_fd(sh,1,old);bw_fd_release(old);
    BwStrBuf out={0};char buf[256];ptrdiff_t n;
    while((n=bw_fd_read(r,buf,sizeof(buf),NULL))>0) CHECK(bw_sb_append(&out,buf,(size_t)n));
    bw_fd_release(r);
    CHECK(n==0);
    if(result.status!=status||strcmp(out.data?out.data:"",expected)) fprintf(stderr,"脚本: %s\n实际: [%s], %d; 期望: [%s], %d\n",script,out.data?out.data:"",result.status,expected,status);
    CHECK(result.status==status);CHECK(!strcmp(out.data?out.data:"",expected));bw_sb_destroy(&out);
}
static void cli(BwShell *sh,const char *const *argv,size_t argc,const char *input,const char *expected,int code)
{
    BwFd *r=NULL,*w=NULL,*in=NULL,*writer=NULL;
    CHECK(bw_fd_pipe(&r,&w,NULL));CHECK(bw_fd_pipe(&in,&writer,NULL));
    if(input) CHECK(bw_fd_write(writer,input,strlen(input),NULL)==(ptrdiff_t)strlen(input));
    bw_fd_release(writer);
    BwFd *oldin=bw_fd_retain(bw_ctx_get_fd(sh,0)),*oldout=bw_fd_retain(bw_ctx_get_fd(sh,1));
    bw_ctx_set_fd(sh,0,in);bw_fd_release(in);
    bw_ctx_set_fd(sh,1,w);bw_fd_release(w);
    BwExecResult res=bw_shell_exec_external(sh,argv,argc,NULL,0);
    bw_ctx_set_fd(sh,0,oldin);bw_fd_release(oldin);
    bw_ctx_set_fd(sh,1,oldout);bw_fd_release(oldout);
    BwStrBuf buf={0};char b[256];ptrdiff_t n;
    while((n=bw_fd_read(r,b,sizeof(b),NULL))>0) CHECK(bw_sb_append(&buf,b,(size_t)n));
    bw_fd_release(r);
    if(res.status!=code||strcmp(buf.data?buf.data:"",expected)) fprintf(stderr,"CLI 实际: [%s] %d, 期望: [%s] %d\n",buf.data?buf.data:"",res.status,expected,code);
    CHECK(res.status==code);CHECK(n==0);CHECK(!strcmp(buf.data?buf.data:"",expected));bw_sb_destroy(&buf);
}
int main(int argc,char **argv)
{
    CHECK(argc==3);
    BwShell *sh=bw_shell_create();CHECK(sh);
    bw_shell_set_builtin_lookup(sh,bw_builtins_lookup);
    const char *c1[]={argv[1],"-c","i=0; printf '%s\\n' \"$((i+=1))${i}\""};
    cli(sh,c1,3,NULL,"11\n",0);
    const char *c2[]={argv[1],"-c","echo \"$0|$1|$#\"","myname","foo"};
    cli(sh,c2,5,NULL,"myname|foo|1\n",0);
    const char *unicode[]={argv[1],"-c","printf '%s' \"$1\"","name","中文 好"};
    cli(sh,unicode,5,NULL,"中文 好",0);
    const char *c3[]={argv[1],"-euo","pipefail","-c","false | true; echo BAD"};
    cli(sh,c3,5,NULL,"",1);
    const char *c4[]={argv[1]};cli(sh,c4,1,"echo stdin\n","stdin\n",0);
    cli(sh,c4,1,"IFS= read -r x\nraw\r\necho \"$x\"\n","raw\r\n",0);
    capture(sh,"printf -v x '%04d:%-5.2s' 7 abc; echo \"$x\"; printf '%s\\n' a b","0007:ab   \na\nb\n",0);
    capture(sh,"printf 'a\\r\\n' | { IFS= read -r x; printf '%s' \"$x\"; }","a\r",0);
    capture(sh,"declare -a arr; arr=(a b); declare -A map; map[k]=v; unset 'arr[0]'; echo \"${arr[1]}:${map[k]}\"","b:v\n",0);
    capture(sh,"test 2 -gt 1 && [ x = x ] && echo okay; false || true; :","okay\n",0);
    capture(sh,"x=outer; f() { local x=inner; echo \"$x\"; return 7; }; f; echo \"$x\"; command -v echo; type -t f","inner\nouter\necho\nfunction\n",0);
    capture(sh,"eval 'echo eval'; set -- a b; shift; echo \"$1\"; shopt -s nullglob; shopt -q nullglob; builtin echo builtin","eval\nb\nbuiltin\n",0);
    capture(sh,"export BW_CLI_TEST=yes; readonly BW_CLI_READONLY=x; echo \"$BW_CLI_TEST\"; unset BW_CLI_TEST; alias xx='echo x'; unalias -a","yes\n",0);
    capture(sh,"read -r x <<EOF\nhello\nEOF\necho \"$x\"","hello\n",0);
    const char *c5[]={argv[1],"-c","trap 'echo finish' EXIT; echo start; exit 7"};
    cli(sh,c5,3,NULL,"start\nfinish\n",7);
    BwFd *file=bw_fd_open(bw_shell_cwd(sh),"builtins_cli_fixture.sh",BW_OPEN_WRITE_TRUNC,NULL);CHECK(file);
    const char *script="echo \"$1\"\n";
    CHECK(bw_fd_write(file,script,strlen(script),NULL)==(ptrdiff_t)strlen(script));bw_fd_release(file);
    capture(sh,"set -- orig; source ./builtins_cli_fixture.sh temp; echo \"$1\"","temp\norig\n",0);
    const char *c6[]={argv[1],"builtins_cli_fixture.sh","script"};cli(sh,c6,3,NULL,"script\n",0);
    remove("builtins_cli_fixture.sh");
    BwStrBuf probe={0};
    CHECK(bw_sb_appendf(&probe,"printf 'abc' | '%s' --echo-stdin",argv[2]));
    const char *mixed[]={argv[1],"-c",probe.data};cli(sh,mixed,3,NULL,"abc",0);
    bw_sb_destroy(&probe);
    capture(sh,"cd .; pwd -L >/dev/null; cd - >/dev/null; pwd -P >/dev/null","",0);
    capture(sh,"echo -ne 'a\\tb'; printf '%b|%x|%o|%u|%c|%%\\n' '\\n' 15 8 9 z","a\tb\n|f|10|9|z|%\n",0);
    capture(sh,"printf 'a:b:c\\n' | { IFS=: read -ra parts; printf '%s:%s:%s' \"${parts[0]}\" \"${parts[1]}\" \"${parts[2]}\"; }","a:b:c",0);
    capture(sh,"for i in 1 2 3; do if test \"$i\" -eq 2; then continue; fi; echo \"$i\"; break; done","1\n",0);
    capture(sh,"declare -i count=1+2; f() { local count=5; declare -g count=9; echo \"$count\"; }; f; echo \"$count\"; unset -f f","5\n9\n",0);
    /* read 使用进入命令时的 IFS，即使目标本身是 IFS。 */
    capture(sh,"IFS=:; read IFS rest <<<'left:right'; printf '%s|%s' \"$IFS\" \"$rest\"; unset IFS; IFS=$' \t\n'","left|right",0);
    capture(sh,"IFS=:; read -a IFS <<<'one:two'; printf '<%s>' \"${IFS[@]}\"; unset IFS; IFS=$' \t\n'","<one><two>",0);
    capture(sh,"declare -a arr=(one 'two words'); arr+=(three); declare -p arr","declare -a arr=([0]=\"one\" [1]=\"two words\" [2]=\"three\")\n",0);
    capture(sh,"outer=(global); f() { local outer=(local value); declare -g outer=(new global); printf '%s' \"${outer[1]}\"; }; f; printf ':%s' \"${outer[0]}\"","value:new",0);
    capture(sh,"printf '%.2147483647s' x","x",0);
    capture(sh,"set >&-","",1);
    capture(sh,"alias out='echo test'; alias >&-","",1);
    capture(sh,"trap 'echo ignored' EXIT; trap >&-","",1);
    BwHistory *history=bw_history_create(0);CHECK(history);
    CHECK(bw_history_add(history,"echo history",12));
    bw_shell_set_history(sh,history);
    capture(sh,"history >&-","",1);
    bw_shell_set_history(sh,NULL);bw_history_destroy(history);
    capture(sh,"trap 'echo ignored' EXIT; trap - EXIT; history -c; history","",0);
    const char *c_trap[]={argv[1],"-c","trap 'echo finished' EXIT; echo \"$(echo child)\"; (echo subshell); echo pipeline | { read -r x; echo \"$x\"; }"};
    cli(sh,c_trap,3,NULL,"child\nsubshell\npipeline\nfinished\n",0);
    const char *c_assign[]={argv[1],"-c","set -u; unset absent; v=$absent; echo unreachable"};
    cli(sh,c_assign,3,NULL,"",127);
    const char *c_redir[]={argv[1],"-c","set -u; unset absent; : >\"$absent\"; echo unreachable"};
    cli(sh,c_redir,3,NULL,"",127);
    const char *c_arith[]={argv[1],"-c","set -- 3; n=2; echo \"$(( $1 + ${n} + $(echo 4) + $((1+1)) ))\""};
    cli(sh,c_arith,3,NULL,"11\n",0);
    const char *persist[]={argv[1],"-c","exec 3>builtins_cli_fd.tmp; echo saved >&3; exec 3>&-; read -r x <builtins_cli_fd.tmp; echo \"$x\""};
    cli(sh,persist,3,NULL,"saved\n",0);remove("builtins_cli_fd.tmp");
    bw_shell_destroy(sh);return 0;
}
