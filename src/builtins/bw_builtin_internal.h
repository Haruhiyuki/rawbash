#ifndef BW_BUILTIN_INTERNAL_H
#define BW_BUILTIN_INTERNAL_H
#include "builtins/bw_builtins.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#define BI(name) BwExecResult bw_bi_##name(BwShell *sh, int argc, const char *const *argv)
static inline BwExecResult result(int n) { return (BwExecResult){BW_FLOW_NORMAL, n & 255, 0}; }
static inline bool eq(const char *a, const char *b) { return strcmp(a,b)==0; }
static inline const char *str(const BwStrBuf *s) { return s->data ? s->data : ""; }
static inline BwExecResult err(BwShell *sh, const char *name, const char *msg, int status) {
    bw_ctx_printf_fd(sh,2,"%s: %s\n",name,msg); return result(status);
}
static inline bool ident(const char *s) {
    if (!(*s=='_' || isalpha((unsigned char)*s))) return false;
    for (++s; *s; ++s) if (!(*s=='_' || isalnum((unsigned char)*s))) return false;
    return true;
}
static inline bool integer(const char *s, intmax_t *n, int base) {
    char *end; errno=0; *n=strtoimax(s,&end,base);
    return end!=s && !*end && errno!=ERANGE;
}
static inline bool write_buf(BwShell *sh, int fd, const BwStrBuf *s) {
    return !s->len || bw_ctx_write_fd(sh,fd,s->data,s->len)==(ptrdiff_t)s->len;
}
static inline bool quote(BwStrBuf *out,const char *s) {
    if (!bw_sb_push_char(out,'\'')) return false;
    for (;*s;++s) {
        if (*s=='\'') { if (!bw_sb_append_cstr(out,"'\\''")) return false; }
        else if (!bw_sb_push_char(out,*s)) return false;
    }
    return bw_sb_push_char(out,'\'');
}
bool bw_bi_read_all(BwFd *, BwStrBuf *);
bool bw_bi_assign(BwShell *, const char *, const char *);
BI(cd); BI(pwd); BI(pushd); BI(popd); BI(dirs); BI(type); BI(command); BI(builtin);
BI(echo); BI(printf); BI(read); BI(mapfile); BI(getopts);
BI(export); BI(unset); BI(declare); BI(local); BI(readonly);
BI(jobs); BI(wait); BI(kill); BI(exit); BI(return); BI(break); BI(continue); BI(shift); BI(source); BI(eval); BI(exec);
BI(set); BI(shopt); BI(alias); BI(unalias); BI(trap); BI(history);
BI(help); BI(test); BI(true); BI(false);
#endif
