#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#endif
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "tools.h"

int tool_grep(Tool *,int,char **);
int tool_find(Tool *,int,char **);
int tool_xargs(Tool *,int,char **);
int tool_sed(Tool *,int,char **);
int tool_diff(Tool *,int,char **);

static bool write_all(BwFd *fd,const void *p,size_t n)
{
    while (n) {
        ptrdiff_t z=bw_fd_write(fd,p,n,NULL);
        if (z<=0) return false;
        p=(const char *)p+z; n-=(size_t)z;
    }
    return true;
}
void diagnostic(Tool *t,const char *p,const char *m,int e)
{
    (void)e;
    t->failed=true;
    if (p) { (void)write_all(t->err,p,strlen(p)); (void)write_all(t->err,": ",2); }
    (void)write_all(t->err,m,strlen(m)); (void)write_all(t->err,"\n",1);
}
bool emit(Tool *t,const void *p,size_t n)
{
    if (!write_all(t->out,p,n)) { t->failed=t->output_failed=true; return false; }
    return true;
}
bool say(Tool *t,const char *s) { return emit(t,s,strlen(s)); }
BwFd *input(Tool *t,const char *path)
{
    BwFd *fd=!strcmp(path,"-")?bw_fd_retain(t->in):bw_fd_open_raw(t->cwd,path,BW_OPEN_READ,NULL);
    if (!fd) diagnostic(t,path,"打开失败",0);
    return fd;
}
ptrdiff_t read_input(Tool *t,BwFd *fd,const char *p,void *b,size_t n)
{
    ptrdiff_t z=bw_fd_read(fd,b,n,NULL);
    if (z<0) diagnostic(t,p,"读取失败",0);
    return z;
}
bool separator(char c) { return c=='/' || c=='\\'; }
bool join_path(BwStrBuf *out,const char *dir,const char *name)
{
    bw_sb_clear(out);
    return bw_sb_append_cstr(out,dir) && (!*dir || separator(dir[strlen(dir)-1]) || bw_sb_push_char(out,'/')) &&
        bw_sb_append_cstr(out,name);
}
typedef int (*Fn)(Tool *,int,char **);
static void file_write(const char *cwd,const char *path,const void *p,size_t n)
{
    BwFd *fd=bw_fd_open_raw(cwd,path,BW_OPEN_WRITE_TRUNC,NULL);
    assert(fd && write_all(fd,p,n)); bw_fd_release(fd);
}
static BwStrBuf file_read(const char *cwd,const char *path)
{
    BwStrBuf b={0};
    BwFd *fd=bw_fd_open_raw(cwd,path,BW_OPEN_READ,NULL);
    assert(fd);
    char buf[4096]; ptrdiff_t n;
    while ((n=bw_fd_read(fd,buf,sizeof(buf),NULL))>0) assert(bw_sb_append(&b,buf,(size_t)n));
    assert(n==0 && bw_sb_reserve(&b,0)); bw_fd_release(fd); return b;
}
static BwStrBuf run(const char *cwd,Fn fn,int want,const void *in,size_t inlen,int argc,char **argv)
{
    BwFd *fd=bw_fd_temp_readonly(in,inlen,NULL);
    BwFd *out=bw_fd_open_raw(cwd,".output",BW_OPEN_WRITE_TRUNC,NULL);
    BwFd *err=bw_fd_open_raw(cwd,".error",BW_OPEN_WRITE_TRUNC,NULL);
    assert(fd && out && err);
    Tool t={"test",cwd,fd,out,err,false,false};
    int rc=fn(&t,argc,argv);
    bw_fd_release(fd); bw_fd_release(out); bw_fd_release(err);
    if (rc!=want) {
        BwStrBuf e=file_read(cwd,".error");
        fprintf(stderr,"退出码: 实际 %d，期望 %d，诊断: %s\n",rc,want,e.data);
        bw_sb_destroy(&e);
    }
    assert(rc==want);
    return file_read(cwd,".output");
}
static void check(const char *cwd,Fn fn,int want,const void *in,size_t inlen,const char *expected,size_t len,int argc,char **argv)
{
    BwStrBuf out=run(cwd,fn,want,in,inlen,argc,argv);
    if (out.len!=len || memcmp(out.data,expected,len)) fprintf(stderr,"输出不符: [%s]，期望 [%.*s]\n",out.data,(int)len,expected);
    assert(out.len==len && !memcmp(out.data,expected,len)); bw_sb_destroy(&out);
}
#define CHECK(fn,rc,in,expected,...) do { \
    char *av[]={__VA_ARGS__}; \
    check(cwd,fn,rc,in,sizeof(in)-1,expected,sizeof(expected)-1,(int)(sizeof(av)/sizeof(av[0])),av); \
} while (0)
#define HAS(fn,rc,needle,...) do { \
    char *av[]={__VA_ARGS__}; BwStrBuf b=run(cwd,fn,rc,"",0,(int)(sizeof(av)/sizeof(av[0])),av); \
    assert(strstr(b.data,needle)); bw_sb_destroy(&b); \
} while (0)
static void assert_file(const char *cwd,const char *p,const char *expected)
{
    BwStrBuf b=file_read(cwd,p);
    assert(b.len==strlen(expected) && !memcmp(b.data,expected,b.len)); bw_sb_destroy(&b);
}
static void grep_tests(const char *cwd)
{
    CHECK(tool_grep,0,"one\nTwo\nthree\n","2:Two\n","-in","two");
    CHECK(tool_grep,1,"one\n","","two");
    CHECK(tool_grep,2,"one\n","","-E","[");
    CHECK(tool_grep,2,"one\n","","\\1");
    CHECK(tool_grep,0,"ab\na+b\n","ab\n","a\\+b");
    CHECK(tool_grep,0,"ab\na+b\n","a+b\n","a+b");
    CHECK(tool_grep,0,"ab\na+b\n","a+b\n","-F","a+b");
    CHECK(tool_grep,0,"aaaa\nbbb\nc\n","aaaa\nbbb\n","-E","-e","a+","-e","b+");
    CHECK(tool_grep,0,"a aa aaa\n","aa\naaa\n","-Eo","aa+");
    CHECK(tool_grep,0,"a cat scatter cat!\n","cat\ncat\n","-ow","cat");
    CHECK(tool_grep,0,"..\n",".\n.\n","-Eow",".");
    CHECK(tool_grep,0,"foo-barx foo-bar\n","foo\nfoo-bar\n","-Eow","foo|foo-bar");
    CHECK(tool_grep,0,"x\nxx\n","x\n","-x","x");
    CHECK(tool_grep,0,"a\nb\na\n","1\n","-vc","a");
    CHECK(tool_grep,0,"a\nb\n","","-q","a");
    CHECK(tool_grep,1,"a\nb\n","","-q","z");
    CHECK(tool_grep,0,"0\nhit\n2\n3\n4\nhit\n6\n","1-0\n2:hit\n3-2\n--\n5-4\n6:hit\n7-6\n","-nC","1","hit");
    CHECK(tool_grep,0,"a\nz\na\n","a\n--\na\n","-A0","a");
    CHECK(tool_grep,0,"0\nhit\n2\n","0\nhit\n","-B1","hit");
    CHECK(tool_grep,0,"0\nhit\n2\n","hit\n2\n","-A1","hit");
    CHECK(tool_grep,0,"a\na\n","a\n","-m1","a");
    CHECK(tool_grep,0,"a\n","a\n","--","a");
    CHECK(tool_grep,2,"","","-Z");
    CHECK(tool_grep,2,"","","a","missing");
    CHECK(tool_grep,0,"","tree/a.txt\n","-l","needle","tree/a.txt");
    CHECK(tool_grep,1,"","tree/b.bin\n","-L","needle","tree/b.bin");
    HAS(tool_grep,0,"needle","-r","needle","tree");
#ifndef _WIN32
    CHECK(tool_grep,0,"","tree/a.txt:needle\n","-r","needle","tree");
    CHECK(tool_grep,1,"","","-r","needle","tree/loop");
    CHECK(tool_grep,0,"","tree/a.txt:needle\n","-R","needle","tree");
    assert_file(cwd,".error","grep: tree/loop: recursive directory loop\n");
#endif
    CHECK(tool_grep,0,"*a\nx\n","*a\n","^*a");
    CHECK(tool_grep,0,"*a\nx\n","*a\n","xq\\|*a");
    CHECK(tool_grep,0,"a$b^c\n","a$b^c\n","a$b^c");
    CHECK(tool_grep,0,"z\n","z\n","a\\|");
    CHECK(tool_grep,2,"","","a\\");
    CHECK(tool_grep,2,"","","[z-a]");
    CHECK(tool_grep,2,"","","[[:bogus:]]");
    CHECK(tool_grep,0,"a\nb\nc\n","a\nb\n","-e","a\nb");
    CHECK(tool_grep,0,"foo\nbar\n","foo\nbar\n","-e","foo\n");
    CHECK(tool_grep,0,"needle\r\n","needle\n","-f","-","tree/a.txt");
    CHECK(tool_grep,1,"","","--file=tree/b.bin","tree/a.txt");
    CHECK(tool_grep,0,"","needle\n","-vf","tree/b.bin","tree/a.txt");
    CHECK(tool_grep,2,"a\nb\0c","","-f","-");
    CHECK(tool_grep,0,"","tree/a.txt:needle\n","-r","--exclude-dir=skip","--exclude=*","--include=*.txt","needle","tree");
    CHECK(tool_grep,1,"","","-r","--include=*.txt","--exclude=a.*","needle","tree");
    CHECK(tool_grep,0,"","needle\n","--include=tree/a.txt","needle","tree/a.txt");
    CHECK(tool_grep,1,"","","--exclude=tree/a.txt","needle","tree/a.txt");
    CHECK(tool_grep,1,"","","-m0","needle","missing");
    CHECK(tool_grep,2,"","","-m0","[");
    CHECK(tool_grep,0,"a\0b\n","","b");
    CHECK(tool_grep,1,"a\0b\n","","-Iv","z");
    CHECK(tool_grep,0,"a\0b\n","a\0b\n","-Ia","b");
    CHECK(tool_grep,0,"a\0b\n","1\n","--count","b");
    CHECK(tool_grep,0,"1\n2\n3\n","1\n2\n","-A0","-C1","2");
    CHECK(tool_grep,0,"abc\n","1:abc\n","--line-number","--ignore-case","--regexp=ABC","--color=auto");
    CHECK(tool_grep,2,"","","--color=always","a");
    CHECK(tool_grep,2,"","","a",".output");
    CHECK(tool_grep,1,"","","-q","a",".output");
    CHECK(tool_grep,0,"","","-q","needle","missing","tree/a.txt");
    /* 跨 1 MiB 二进制分块边界：不漏跨界字面量、不在人工边界误命中 ^/$、-c 不重复计数。 */
    size_t split_size=2u*1024u*1024u+64u;
    char *split_bin=malloc(split_size);
    assert(split_bin);
    memset(split_bin,'x',split_size);
    split_bin[0]=0;
    memcpy(split_bin+1024u*1024u-2u,"SPLIT",5);
    file_write(cwd,"split.bin",split_bin,split_size);
    CHECK(tool_grep,0,"","","SPLIT","split.bin");
    assert_file(cwd,".error","grep: split.bin: binary file matches\n");
    CHECK(tool_grep,0,"","1\n","-c","x","split.bin");
    CHECK(tool_grep,1,"","","^LIT","split.bin");
    CHECK(tool_grep,1,"","","SP$","split.bin");
    free(split_bin);
    assert(bw_pal_unlink(cwd,"split.bin",false,NULL));
    size_t large_size=33u*1024u*1024u;
    char *large=malloc(large_size);
    assert(large);
    memset(large,'x',large_size);
    large[0]=0;
    memcpy(large+large_size-6,"needle",6);
    file_write(cwd,"large.bin",large,large_size);
    CHECK(tool_grep,0,"","","needle","large.bin");
    assert_file(cwd,".error","grep: large.bin: binary file matches\n");
    CHECK(tool_grep,1,"","large.bin\n","-IL","needle","large.bin");
    memcpy(large,"needle",6);
    large[large_size-1]=0;
    file_write(cwd,"large.bin",large,large_size);
    free(large);
    CHECK(tool_grep,0,"","","needle","large.bin");
    assert_file(cwd,".error","grep: large.bin: binary file matches\n");
    CHECK(tool_grep,1,"","","-Iv","missing","large.bin");
    assert(bw_pal_unlink(cwd,"large.bin",false,NULL));
    BwStrBuf longline={0};
    for (size_t j=0;j<1500;++j) assert(bw_sb_push_char(&longline,'a'));
    char *a[]={"-E","a+"};
    BwStrBuf out=run(cwd,tool_grep,0,longline.data,longline.len,2,a);
    assert(out.len==longline.len+1 && !memcmp(out.data,longline.data,longline.len) && out.data[longline.len]=='\n');
    bw_sb_destroy(&out); bw_sb_destroy(&longline);
}
static void find_tests(const char *cwd,char *self)
{
    CHECK(tool_find,0,"","tree/a.txt\n","tree","-type","f","(","-name","*.txt","-o","-name","none",")");
    CHECK(tool_find,0,"","tree/a.txt\0","tree","-name","a.txt","-print0");
    CHECK(tool_find,0,"","tree/a.txt\n","tree","-mindepth","1","-name","A.TXT","-iname","a.txt","-o","-name","a.txt");
    CHECK(tool_find,0,"","tree/a.txt\n","tree","-type","f","-size","+0c","!","-name","*.bin");
    CHECK(tool_find,0,"","tree\n","tree","-maxdepth","0");
    CHECK(tool_find,0,"","tree/a.txt\n","tree","-name","skip","-prune","-o","(","-name","*.txt","-o","-name","hidden",")","-print");
    CHECK(tool_find,1,"","","tree","-wat");
    CHECK(tool_find,1,"","","tree","-print","-o");
    CHECK(tool_find,1,"","","tree","(","-print");
    CHECK(tool_find,1,"","","tree","-exec",self);
    CHECK(tool_find,0,"","[tree/a.txt]\n","tree","-name","a.txt","-exec",self,"--probe","{}",";");
    HAS(tool_find,0,"[tree/a.txt]","tree","-type","f","-exec",self,"--probe","{}","+");
#ifndef _WIN32
    CHECK(tool_find,0,"","tree/loop\n","tree","-type","l");
#endif
}
static void xargs_tests(const char *cwd,char *self)
{
    CHECK(tool_xargs,0,"a\0b c\0d\0","[a][b c]\n[d]\n","-0","-n2",self,"--probe");
    CHECK(tool_xargs,0,"\0a\0\0","[][a]\n[]\n","-0","-n2",self,"--probe");
    assert(bwtools_xargs_token_budget(0,0,0,0));
    assert(bwtools_xargs_token_budget(8,8,8*17,0));
    /* 只用整数检查容量和字节边界，无需分配大块内存。 */
    assert(!bwtools_xargs_token_budget(0,0,32u*1024u*1024u,0));
    assert(!bwtools_xargs_token_budget(0,(32u*1024u*1024u)/sizeof(char *),0,0));
    CHECK(tool_xargs,0,"a 'b c' \"d e\" f\\ g","[a][b c][d e][f g]\n",self,"--probe");
    CHECK(tool_xargs,0,"a,b c,","[a][b c]\n","-d",",",self,"--probe");
    CHECK(tool_xargs,0,"a b\nc\n","[x=a b]\n[x=c]\n","-I","{}",self,"--probe","x={}");
    CHECK(tool_xargs,0,"","","-r",self,"--probe");
    CHECK(tool_xargs,0,"","\n",self,"--probe");
    CHECK(tool_xargs,1,"'unclosed","",self,"--probe");
    CHECK(tool_xargs,127,"x","","bwtools-command-does-not-exist");
    CHECK(tool_xargs,123,"x","",self,"--fail");
    CHECK(tool_xargs,123,"x","",self,"--fail127");
    CHECK(tool_xargs,124,"x y","[x]\n","-n1",self,"--stop255");
#ifndef _WIN32
    CHECK(tool_xargs,126,"x","","./tree/a.txt");
#endif
    CHECK(tool_xargs,0,"x y","x y\n","-n2");
    CHECK(tool_xargs,1,"x","","-n0");
}
static void sed_tests(const char *cwd)
{
    CHECK(tool_sed,0,"1\n2\n3\n4\n","1\n2\n3\n","-n","1,3p");
    CHECK(tool_sed,0,"one\nTwo\nthree\n","Two\n","-n","\\%Two%p");
    CHECK(tool_sed,0,"aaa\nb\n","xxx\nb\n","s|a|x|g");
    CHECK(tool_sed,0,"a|b\n","aXb\n","-E","s|\\||X|");
    CHECK(tool_sed,0,"ab ab\n","ba ba\n","s/\\(a\\)\\(b\\)/\\2\\1/g");
    CHECK(tool_sed,0,"ab\n","<ab>b\n","-E","s/(a)b/<&>\\1/;s/a$/b/");
    CHECK(tool_sed,0,"a a A\n","a X X\n","s/a/X/2gi");
    CHECK(tool_sed,0,"a\nb\n","A\nb\n","1{s/a/A/;p;d}");
    CHECK(tool_sed,0,"a\nb\n","A\n","-n","1{s/a/A/;p;}");
    CHECK(tool_sed,0,"a\nb\nc\n","a\ninsert\nb\nafter\nchanged\n","-e","2i\\\ninsert","-e","2a\\\nafter","-e","3c\\\nchanged");
    CHECK(tool_sed,0,"abc\n","xyz\n","y/abc/xyz/");
    CHECK(tool_sed,0,"a\nb\nc\n","1\na\n2\nb\n","=;2q");
    CHECK(tool_sed,0,"a\nb\n","b\n","-n","$p");
    CHECK(tool_sed,0,"a\nb\n","b\n","-n","1!p");
    CHECK(tool_sed,0,"a\n","a\n&\\\n","s/a/&\\n\\&\\\\/");
    CHECK(tool_sed,0,"abc\n","Xabc\n","s/^/X/g");
    CHECK(tool_sed,1,"a\n","","-e","p","-e","z");
    CHECK(tool_sed,1,"a\n","","-Z","p");
    CHECK(tool_sed,1,"a\n","","s/a/\\1/");
    CHECK(tool_sed,0,"a\nb\n","X\nb\n","/a/s//X/");
    CHECK(tool_sed,0,"a\nb\n","a\na\n","-n","/a/p;//p");
    CHECK(tool_sed,1,"a\n","","s//X/");
    CHECK(tool_sed,1,"a\n","","-n","//p");
    CHECK(tool_sed,1,"a\n","","-n","//!p");
    CHECK(tool_sed,1,"a\n","","2s/a/b/;s//X/");
    file_write(cwd,"edit.txt","hello\n",6);
#ifndef _WIN32
    BwStrBuf mode_path={0};
    assert(join_path(&mode_path,cwd,"edit.txt") && chmod(mode_path.data,0640)==0);
#endif
    CHECK(tool_sed,0,"","","-i.bak","s/hello/world/","edit.txt");
    assert_file(cwd,"edit.txt","world\n"); assert_file(cwd,"edit.txt.bak","hello\n");
#ifndef _WIN32
    struct stat mode;
    assert(stat(mode_path.data,&mode)==0 && (mode.st_mode&0777)==0640);
    bw_sb_destroy(&mode_path);
#endif
    CHECK(tool_sed,1,"","","-i.bak","s//bad/","edit.txt");
    assert_file(cwd,"edit.txt","world\n"); assert_file(cwd,"edit.txt.bak","hello\n");
    CHECK(tool_sed,0,"","","-i.bak","s/world/world/","edit.txt");
    assert_file(cwd,"edit.txt.bak","world\n");
    assert(bw_pal_mkdir(cwd,"edit.txt.block",NULL));
    CHECK(tool_sed,1,"","","-i.block","s/world/blocked/","edit.txt");
    assert_file(cwd,"edit.txt","world\n");
    assert(bw_pal_rmdir(cwd,"edit.txt.block",NULL));
    CHECK(tool_sed,1,"","","-i","s/world/bad/;z","edit.txt");
    assert_file(cwd,"edit.txt","world\n");
    CHECK(tool_sed,0,"","","-i","s/world/good/","edit.txt");
    assert_file(cwd,"edit.txt","good\n");
}
static void diff_tests(const char *cwd)
{
    file_write(cwd,"left","a\nb\nc\n",6); file_write(cwd,"right","a\nB\nd\n",6);
    CHECK(tool_diff,0,"","","left","left");
    file_write(cwd,"a.txt","needle\n",7);
    CHECK(tool_diff,0,"","","tree","a.txt");
    CHECK(tool_diff,0,"","","a.txt","tree");
    CHECK(tool_diff,2,"","","tree","left");
    assert(bw_pal_unlink(cwd,"a.txt",false,NULL));
    CHECK(tool_diff,1,"","--- left\n+++ right\n@@ -1,3 +1,3 @@\n a\n-b\n-c\n+B\n+d\n","-u","left","right");
    CHECK(tool_diff,1,"","Files left and right differ\n","-q","left","right");
    CHECK(tool_diff,2,"","","left","missing");
    CHECK(tool_diff,2,"","","-Z","left","right");
    file_write(cwd,"right","a\nB\nc\n",6);
    CHECK(tool_diff,0,"","","-i","left","right");
    file_write(cwd,"left","a  b\n",5); file_write(cwd,"right","a b \n",5);
    CHECK(tool_diff,0,"","","-b","left","right");
    file_write(cwd,"right","ab\n",3);
    CHECK(tool_diff,0,"","","-w","left","right");
    file_write(cwd,"left","a\0b",3); file_write(cwd,"right","a\0c",3);
    CHECK(tool_diff,1,"","Binary files left and right differ\n","left","right");
    CHECK(tool_diff,0,"","","left","left");
    HAS(tool_diff,1,"Only in","-r","tree","other");
    assert(bw_pal_mkdir(cwd,"other/skip",NULL));
    file_write(cwd,"other/skip/hidden","new\n",4);
    HAS(tool_diff,1,"+new","-r","tree","other");
    assert(bw_pal_unlink(cwd,"other/skip/hidden",false,NULL));
    assert(bw_pal_rmdir(cwd,"other/skip",NULL));
    file_write(cwd,"left","a\nb\nc\nd\ne\nf\ng\n",14);
    file_write(cwd,"right","a\nX\nc\nd\ne\nY\ng\n",14);
    CHECK(tool_diff,1,"","--- left\n+++ right\n@@ -2 +2 @@\n-b\n+X\n@@ -6 +6 @@\n-f\n+Y\n","-U","0","left","right");
}
#ifndef _WIN32
static void special_path_tests(const char *cwd)
{
    assert(bw_pal_mkdir(cwd,"a\\b",NULL));
    file_write(cwd,"a\\b/child","needle\n",7);
    CHECK(tool_find,0,"","a\\b/child\n","a\\b","-type","f");
    CHECK(tool_grep,0,"","a\\b/child:needle\n","-r","needle","a\\b");
    assert(bw_pal_unlink(cwd,"a\\b/child",false,NULL));
    assert(bw_pal_rmdir(cwd,"a\\b",NULL));

    assert(bw_pal_mkdir(cwd,"fifo1",NULL));
    assert(bw_pal_mkdir(cwd,"fifo2",NULL));
    BwStrBuf a={0},b={0};
    assert(join_path(&a,cwd,"fifo1/stream") && join_path(&b,cwd,"fifo2/stream"));
    assert(mkfifo(a.data,0600)==0 && mkfifo(b.data,0600)==0);
    /* 无写入端时递归比较也必须立即返回。 */
    HAS(tool_diff,1,"special files","-r","fifo1","fifo2");
    /* 显式操作数仍然允许从 FIFO 读取。 */
    pid_t child=fork();
    assert(child>=0);
    if (!child) {
        int fd=open(a.data,O_WRONLY);
        if (fd<0 || write(fd,"same\n",5)!=5 || close(fd)) _exit(1);
        fd=open(b.data,O_WRONLY);
        if (fd<0 || write(fd,"same\n",5)!=5 || close(fd)) _exit(1);
        _exit(0);
    }
    CHECK(tool_diff,0,"","","fifo1/stream","fifo2/stream");
    int status;
    assert(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==0);
    assert(unlink(a.data)==0 && unlink(b.data)==0);
    assert(bw_pal_rmdir(cwd,"fifo1",NULL) && bw_pal_rmdir(cwd,"fifo2",NULL));
    bw_sb_destroy(&a); bw_sb_destroy(&b);
}
#endif
int main(int argc,char **argv)
{
#ifdef _WIN32
    assert(_setmode(_fileno(stdout),_O_BINARY)!=-1);
#endif
    if (argc>1 && !strcmp(argv[1],"--probe")) {
        for (int i=2;i<argc;++i) printf("[%s]",argv[i]);
        puts(""); return 0;
    }
    if (argc>1 && !strcmp(argv[1],"--stop255")) {
        for (int i=2;i<argc;++i) printf("[%s]",argv[i]);
        puts(""); return 255;
    }
    if (argc>1 && !strcmp(argv[1],"--fail")) return 7;
    if (argc>1 && !strcmp(argv[1],"--fail127")) return 127;
    BwStrBuf root={0},base={0},self={0};
    assert(bw_pal_temp_dir(&base) && bw_pal_self_exe(&self));
    BwStrBuf tmpl={0};
    assert(join_path(&tmpl,base.data,"bash-win-search-test.XXXXXX"));
    assert(bw_pal_mktemp(base.data,tmpl.data,true,&root,NULL));
    bw_sb_destroy(&tmpl);
    const char *cwd=root.data;
    assert(bw_pal_mkdir(cwd,"tree",NULL));
    assert(bw_pal_mkdir(cwd,"tree/skip",NULL));
    assert(bw_pal_mkdir(cwd,"other",NULL));
    file_write(cwd,"tree/a.txt","needle\n",7);
    file_write(cwd,"tree/b.bin","",0);
    file_write(cwd,"tree/skip/hidden","",0);
#ifndef _WIN32
    BwStrBuf loop={0};
    assert(join_path(&loop,cwd,"tree/loop") && symlink(".",loop.data)==0);
    bw_sb_destroy(&loop);
#endif
    const char *names[]={"grep","find","xargs","sed","diff"};
    Fn fns[]={tool_grep,tool_find,tool_xargs,tool_sed,tool_diff};
    for (size_t i=0;i<sizeof(fns)/sizeof(*fns);++i) {
        char *args[]={"--help"};
        BwStrBuf help=run(cwd,fns[i],0,"",0,1,args);
        BwStrBuf err=file_read(cwd,".error");
        assert(!err.len && strstr(help.data,"Usage: ") && strstr(help.data,names[i]));
        bw_sb_destroy(&help); bw_sb_destroy(&err);
    }
    grep_tests(cwd); find_tests(cwd,self.data); xargs_tests(cwd,self.data); sed_tests(cwd); diff_tests(cwd);
#ifndef _WIN32
    special_path_tests(cwd);
#endif
    const char *files[]={".output",".error","tree/a.txt","tree/b.bin","tree/skip/hidden","edit.txt","edit.txt.bak","left","right"};
    for (size_t i=0;i<sizeof(files)/sizeof(files[0]);++i) assert(bw_pal_unlink(cwd,files[i],false,NULL));
#ifndef _WIN32
    assert(bw_pal_unlink(cwd,"tree/loop",false,NULL));
#endif
    assert(bw_pal_rmdir(cwd,"tree/skip",NULL) && bw_pal_rmdir(cwd,"tree",NULL) && bw_pal_rmdir(cwd,"other",NULL));
    assert(bw_pal_rmdir(base.data,root.data,NULL));
    bw_sb_destroy(&root); bw_sb_destroy(&base); bw_sb_destroy(&self);
    puts("批次 C 搜索工具测试通过"); return 0;
}
