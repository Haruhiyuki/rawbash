#include "builtins/bw_builtin_internal.h"
BwBuiltinFn bw_builtins_lookup(const char *name,size_t len)
{
    static const struct { const char *name; BwBuiltinFn fn; } table[]={
#define ENTRY(n) {#n,bw_bi_##n}
        ENTRY(cd),ENTRY(pwd),ENTRY(type),ENTRY(command),ENTRY(builtin),
        ENTRY(echo),ENTRY(printf),ENTRY(read),ENTRY(export),ENTRY(unset),
        ENTRY(declare),{"typeset",bw_bi_declare},ENTRY(local),ENTRY(readonly),
        ENTRY(exit),ENTRY(return),ENTRY(break),ENTRY(continue),ENTRY(shift),
        ENTRY(source),{".",bw_bi_source},ENTRY(eval),ENTRY(exec),ENTRY(set),
        ENTRY(shopt),ENTRY(alias),ENTRY(unalias),ENTRY(trap),ENTRY(history),
        ENTRY(test),{"[",bw_bi_test},ENTRY(true),ENTRY(false),{":",bw_bi_true}
#undef ENTRY
    };
    for(size_t i=0;i<sizeof(table)/sizeof(*table);++i)
        if(strlen(table[i].name)==len && !memcmp(table[i].name,name,len)) return table[i].fn;
    return NULL;
}
BI(true) { (void)sh;(void)argc;(void)argv;return result(0); }
BI(false) { (void)sh;(void)argc;(void)argv;return result(1); }
bool bw_bi_read_all(BwFd *fd,BwStrBuf *out)
{
    char buf[8192]; if(!fd) return false;
    for(;;) {
        ptrdiff_t n=bw_fd_read(fd,buf,sizeof(buf),NULL);
        if(n<=0) return n==0;
        if(!bw_sb_append(out,buf,(size_t)n)) return false;
    }
}
bool bw_bi_assign(BwShell *sh,const char *name,const char *value)
{
    const char *p=strchr(name,'[');
    if(!p) return ident(name)&&bw_var_set(sh,name,value);
    size_t len=strlen(p);
    if(len<3 || p[len-1]!=']') return false;
    BwStrBuf base={0},key={0};
    bool ok=bw_sb_append(&base,name,(size_t)(p-name)) && bw_sb_append(&key,p+1,len-2)
        && ident(str(&base)) && bw_var_array_set(sh,base.data,key.data,value);
    bw_sb_destroy(&base);bw_sb_destroy(&key);return ok;
}
