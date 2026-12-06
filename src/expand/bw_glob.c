#include "expand/bw_glob.h"
#include "expand/bw_pattern_internal.h"
#include "base/bw_utf8.h"
#include "pal/bw_pal.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint32_t fold(uint32_t c,bool nc) { return nc&&c<128?(uint32_t)tolower((int)c):c; }
static bool cls(const char *s,size_t n,uint32_t c,bool nc) {
    if(c>127) return false;
#define C(name,test) if(n==sizeof(name)-1 && !memcmp(s,name,n)) return (test)!=0
    C("alpha",isalpha(c)); C("alnum",isalnum(c)); C("digit",isdigit(c));
    C("lower",nc?isalpha(c):islower(c)); C("upper",nc?isalpha(c):isupper(c));
    C("space",isspace(c)); C("blank",c==' '||c=='\t'); C("xdigit",isxdigit(c));
    C("punct",ispunct(c)); C("cntrl",iscntrl(c)); C("graph",isgraph(c));
    C("print",isprint(c));
#undef C
    return false;
}
size_t bw_class_match(const char *s,size_t n,uint32_t c,bool nc,bool glob,bool *out) {
    size_t i=1; bool neg=false,match=false;
    if(i<n && (s[i]=='^'||(glob&&s[i]=='!'))) { neg=true; ++i; }
    size_t first=i;
    while(i<n) {
        if(s[i]==']' && i>first) { *out=match!=neg; return i+1; }
        if(i+1<n && s[i]=='[' && s[i+1]==':') {
            size_t j=i+2;
            while(j+1<n && !(s[j]==':'&&s[j+1]==']')) ++j;
            if(j+1<n) { match|=cls(s+i+2,j-i-2,c,nc); i=j+2; continue; }
        }
        uint32_t a,b;
        if(s[i]=='\\'&&i+1<n) ++i;
        i+=bw_utf8_decode(s+i,n-i,&a);
        if(i+1<n && s[i]=='-' && s[i+1]!=']') {
            ++i;
            if(s[i]=='\\'&&i+1<n) ++i;
            i+=bw_utf8_decode(s+i,n-i,&b);
            uint32_t f=fold(c,nc);
            match|=fold(a,nc)<=f && f<=fold(b,nc);
        } else match|=fold(a,nc)==fold(c,nc);
    }
    return 0;
}
static size_t charlen(const char *s,size_t n) { uint32_t cp; return bw_utf8_decode(s,n,&cp); }
bool bw_pattern_match(const char *p,size_t pn,const char *s,size_t sn,bool nc) {
    size_t i=0,j=0,star=SIZE_MAX,mark=0;
    while(j<sn) {
        if(i<pn && p[i]=='*') { star=++i; mark=j; continue; }
        bool ok=false; size_t step=1,advance=1;
        uint32_t cp; size_t cp_len=bw_utf8_decode(s+j,sn-j,&cp);
        if(i<pn) {
            if(p[i]=='?') { ok=true; advance=charlen(s+j,sn-j); }
            else if(p[i]=='[' && (step=bw_class_match(p+i,pn-i,cp,nc,true,&ok))) {
                advance=cp_len;
            } else {
                step=1;
                if(p[i]=='\\'&&i+1<pn) ++step;
                ok=fold((unsigned char)p[i+step-1],nc)==fold((unsigned char)s[j],nc);
            }
        }
        if(ok) { i+=step; j+=advance; }
        else if(star!=SIZE_MAX && mark<sn) { mark+=charlen(s+mark,sn-mark); j=mark; i=star; }
        else return false;
    }
    while(i<pn && p[i]=='*') ++i;
    return i==pn;
}
bool bw_pattern_trim_left(const char *s,size_t n,const char *p,size_t m,bool longest,BwStrBuf *o) {
    size_t cut=0;
    for(size_t i=0;;) {
        if(bw_pattern_match(p,m,s,i,false)) { cut=i; if(!longest) break; }
        if(i==n) break;
        i+=charlen(s+i,n-i);
    }
    return bw_sb_append(o,s+cut,n-cut);
}
bool bw_pattern_trim_right(const char *s,size_t n,const char *p,size_t m,bool longest,BwStrBuf *o) {
    size_t cut=n;
    for(size_t i=n;;--i) {
        if(bw_pattern_match(p,m,s+i,n-i,false)) { cut=i; if(!longest) break; }
        if(!i) break;
        while(i>1&&((unsigned char)s[i-1]&0xc0)==0x80) --i;
    }
    return bw_sb_append(o,s,cut);
}
static bool replace_match(BwStrBuf *out,const char *rep,size_t rn,const char *match,size_t mn) {
    for(size_t i=0;i<rn;++i) {
        if(rep[i]=='&') {
            if(!bw_sb_append(out,match,mn)) return false;
        } else {
            if(rep[i]=='\\'&&i+1<rn&&(rep[i+1]=='&'||rep[i+1]=='\\')) ++i;
            if(!bw_sb_push_char(out,rep[i])) return false;
        }
    }
    return true;
}
bool bw_pattern_subst(const char *s,size_t n,const char *p,size_t m,const char *rep,size_t rn,int mode,BwStrBuf *o) {
    if(!m) return bw_sb_append(o,s,n);
    size_t pos=0;
    while(pos<=n) {
        bool found=false;
        size_t start=pos,end=pos;
        for(size_t i=pos;i<=n && !found;) {
            if(mode==2&&i) break;
            for(size_t j=n;;--j) {
                if(bw_pattern_match(p,m,s+i,j-i,false)) { start=i; end=j; found=true; break; }
                if(j==i||mode==3) break;
                while(j>i+1&&((unsigned char)s[j-1]&0xc0)==0x80) --j;
            }
            if(i==n) break;
            i+=charlen(s+i,n-i);
        }
        if(!found) return bw_sb_append(o,s+pos,n-pos);
        if(!bw_sb_append(o,s+pos,start-pos)||!replace_match(o,rep,rn,s+start,end-start)) return false;
        if(mode!=1) return bw_sb_append(o,s+end,n-end);
        pos=end;
        if(end==n) return true;
        if(start==end) {
            size_t k=charlen(s+pos,n-pos);
            if(!bw_sb_append(o,s+pos,k)) return false;
            pos+=k;
        }
    }
    return true;
}
void bw_strlist_init(BwStrList *l) { memset(l,0,sizeof *l); }
void bw_strlist_destroy(BwStrList *l) {
    for(size_t i=0;i<l->count;++i) free(l->items[i]);
    free(l->items); bw_strlist_init(l);
}
bool bw_strlist_push(BwStrList *l,const char *s,size_t n) {
    if(n==SIZE_MAX) return false;
    if(l->count==l->cap) {
        if(l->cap>SIZE_MAX/2/sizeof(char *)) return false;
        size_t cap=l->cap?l->cap*2:8;
        char **p=realloc(l->items,cap*sizeof *p);
        if(!p) return false;
        l->items=p; l->cap=cap;
    }
    char *p=malloc(n+1); if(!p) return false;
    if(n) memcpy(p,s,n);
    p[n]=0; l->items[l->count++]=p; return true;
}
typedef struct { const char *cwd; bool star,dot,nc; BwStrList *out; bool ok; } Glob;
static void walk(Glob *,const char *,const char *,size_t,unsigned);
typedef struct { Glob *g; const char *path,*pat,*rest; size_t n,rn; unsigned depth; bool recurse,trailing; } Scan;
static bool join(BwStrBuf *b,const char *path,const char *name) {
    return bw_sb_append_cstr(b,path) && (!b->len||b->data[b->len-1]=='/'||bw_sb_push_char(b,'/')) && bw_sb_append_cstr(b,name);
}
static bool visit(const char *name,bool dir,void *ud) {
    Scan *s=ud; Glob *g=s->g;
    if(!strcmp(name,".")||!strcmp(name,"..")) return true;
    if(*name=='.'&&!g->dot&&*s->pat!='.'&&!(s->n>1&&s->pat[0]=='\\'&&s->pat[1]=='.')) return true;
    if(!s->recurse && !bw_pattern_match(s->pat,s->n,name,strlen(name),g->nc)) return true;
    BwStrBuf b; bw_sb_init(&b);
    if(!join(&b,s->path,name)) g->ok=false;
    else if(s->recurse) {
        BwStat st;
        bool can_descend=dir&&bw_pal_stat(g->cwd,b.data,false,&st)&&!st.is_symlink;
        if(!s->rn&&(!s->trailing||dir)) {
            if(s->trailing) g->ok=bw_sb_push_char(&b,'/');
            if(g->ok) g->ok=bw_strlist_push(g->out,b.data,b.len);
        }
        if(can_descend&&g->ok)
            walk(g,b.data,s->pat,(size_t)(s->rest-s->pat)+s->rn,s->depth+1);
    } else if(!s->rn&&(!s->trailing||dir)) {
        if(s->trailing) g->ok=bw_sb_push_char(&b,'/');
        if(g->ok) g->ok=bw_strlist_push(g->out,b.data,b.len);
    }
    else if(dir) walk(g,b.data,s->rest,s->rn,s->depth+1);
    bw_sb_destroy(&b); return g->ok;
}
static void walk(Glob *g,const char *path,const char *p,size_t n,unsigned depth) {
    if(!g->ok||depth>128||!n) return;
    size_t k=0; while(k<n&&p[k]!='/') ++k;
    size_t skip=k;
    while(skip<n&&p[skip]=='/') ++skip;
    bool trailing=k<n&&skip==n;
    if(!k) { walk(g,path,p+skip,n-skip,depth+1); return; }
    bool star=g->star&&k==2&&!memcmp(p,"**",2);
    if(star&&skip<n) walk(g,path,p+skip,n-skip,depth+1);
    bool magic=false;
    for(size_t i=0;i<k;++i) {
        if(p[i]=='\\'&&i+1<k) ++i;
        else if(strchr("*?[",p[i])) magic=true;
    }
    if(!magic) {
        BwStrBuf name,b; bw_sb_init(&name); bw_sb_init(&b);
        for(size_t i=0;i<k&&g->ok;++i) {
            if(p[i]=='\\'&&i+1<k) ++i;
            g->ok=bw_sb_push_char(&name,p[i]);
        }
        if(g->ok) g->ok=join(&b,path,name.data?name.data:"");
        BwStat st;
        if(g->ok && bw_pal_stat(g->cwd,b.data,true,&st)&&st.exists) {
            if(skip<n&&st.is_dir) walk(g,b.data,p+skip,n-skip,depth+1);
            else if(skip==n&&(!trailing||st.is_dir)) {
                if(trailing) g->ok=bw_sb_push_char(&b,'/');
                if(g->ok) g->ok=bw_strlist_push(g->out,b.data,b.len);
            }
        }
        bw_sb_destroy(&name); bw_sb_destroy(&b); return;
    }
    Scan s={g,path,p,p+skip,k,n-skip,depth,star,trailing};
    (void)bw_pal_readdir(g->cwd,*path?path:".",visit,&s);
}
static int cmp(const void *a,const void *b) { return strcmp(*(char *const *)a,*(char *const *)b); }
bool bw_glob_expand(const char *cwd,const char *p,size_t n,bool star,bool dot,bool nc,BwStrList *out) {
    Glob g={cwd,star,dot,nc,out,true};
    size_t start=out->count;
    if(n&&p[0]=='/') walk(&g,"/",p+1,n-1,0);
    else if(n>=3&&p[1]==':'&&p[2]=='/') {
        char drive[]={p[0],':','/',0}; walk(&g,drive,p+3,n-3,0);
    } else walk(&g,"",p,n,0);
    if(out->count>start) {
        qsort(out->items+start,out->count-start,sizeof(char *),cmp);
        size_t kept=start;
        for(size_t i=start;i<out->count;++i) {
            if(kept>start&&!strcmp(out->items[i],out->items[kept-1])) free(out->items[i]);
            else out->items[kept++]=out->items[i];
        }
        out->count=kept;
    }
    return g.ok;
}
