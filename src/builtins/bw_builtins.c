#include "builtins/bw_builtin_internal.h"
#include "builtins/bw_builtin_table.h"

static const struct {
    const char *name;
    BwBuiltinFn fn;
    const char *usage, *summary, *details;
} table[] = {
#define ENTRY(name, fn, usage, summary, details) {name, bw_bi_##fn, usage, summary, details},
    BW_BUILTIN_TABLE(ENTRY)
#undef ENTRY
};
#define COUNT (sizeof(table)/sizeof(*table))
BwBuiltinFn bw_builtins_lookup(const char *name,size_t len)
{
    for(size_t i=0;i<COUNT;++i)
        if(strlen(table[i].name)==len && !memcmp(table[i].name,name,len)) return table[i].fn;
    return NULL;
}
void bw_builtins_iter(BwBuiltinNameIterFn cb, void *ud)
{
    if (!cb) return;
    for (size_t i=0; i<COUNT; ++i) if (!cb(table[i].name, ud)) break;
}
BI(help)
{
    bool terse=false;
    int i=1, status=0;
    if (i<argc && eq(argv[i], "-s")) { terse=true; ++i; }
    if (i<argc && eq(argv[i], "--")) ++i;
    else if (i<argc && argv[i][0]=='-') return err(sh, "help", "invalid option", 2);
    if (i==argc) {
        for (size_t j=0; j<COUNT; ++j)
            if (bw_ctx_printf_fd(sh, 1, "%-10s %s\n", table[j].name, table[j].summary)<0) return result(1);
    }
    for (; i<argc; ++i) {
        size_t j=0;
        while (j<COUNT && !eq(argv[i], table[j].name)) ++j;
        if (j==COUNT) {
            bw_ctx_printf_fd(sh, 2, "bash: help: no help topics match `%s'. Try `help'.\n", argv[i]);
            status=1;
            continue;
        }
        if (bw_ctx_printf_fd(sh,1,"%s: %s\n",table[j].name,table[j].usage)<0) return result(1);
        if (!terse && bw_ctx_printf_fd(sh,1,"    %s\n    %s\n",table[j].summary,table[j].details)<0) return result(1);
    }
    return result(status);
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
