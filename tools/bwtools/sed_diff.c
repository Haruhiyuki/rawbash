#include "tools.h"
#include "expand/bw_regex.h"
#include "expand/bw_glob.h"
#include "expand/bw_pattern_internal.h"
#include "base/bw_utf8.h"
#include <ctype.h>

#define FILE_LIMIT (32u*1024u*1024u)
#define LINE_LIMIT 100000u
#define LCS_LIMIT 12000000u
bool bwtools_bre(const char *s,BwStrBuf *out);
BwRegexStatus bwtools_regex_at(const char *pat,const char *s,size_t n,size_t off,bool nc,BwRegexGroup *g,size_t cap);

typedef struct { BwStrBuf bytes; BwSlice *lines; size_t n; bool binary; } Text;
static void text_free(Text *x) { bw_sb_destroy(&x->bytes); free(x->lines); }
static bool text_read(Tool *t,const char *path,Text *x)
{
    BwFd *fd=input(t,path);
    if (!fd) return false;
    char buf[16384]; ptrdiff_t n; bool ok=true;
    while ((n=read_input(t,fd,path,buf,sizeof(buf)))>0) {
        if ((size_t)n>FILE_LIMIT-x->bytes.len || !bw_sb_append(&x->bytes,buf,(size_t)n)) {
            diagnostic(t,path,"file size exceeds memory limit",0); ok=false; break;
        }
        if (memchr(buf,0,(size_t)n)) x->binary=true;
    }
    bw_fd_release(fd);
    if (n<0 || !ok) return false;
    if (!bw_sb_reserve(&x->bytes,0)) goto fail;
    if (x->binary) return true;
    for (size_t i=0;i<x->bytes.len;++i) if (x->bytes.data[i]=='\n') ++x->n;
    if (x->bytes.len && x->bytes.data[x->bytes.len-1]!='\n') ++x->n;
    if (x->n>LINE_LIMIT) { diagnostic(t,path,"too many lines",0); return false; }
    if (!x->n) return true;
    x->lines=calloc(x->n,sizeof(*x->lines));
    if (!x->lines) goto fail;
    size_t off=0;
    for (size_t i=0;i<x->n;++i) {
        const char *s=x->bytes.data+off, *e=memchr(s,'\n',x->bytes.len-off);
        size_t len=e?(size_t)(e-s)+1:x->bytes.len-off;
        x->lines[i]=(BwSlice){s,len}; off+=len;
    }
    return true;
fail:
    diagnostic(t,path,"memory exhausted",ENOMEM); return false;
}
static bool parse_num(const char **s,size_t *n)
{
    *n=0;
    if (!isdigit((unsigned char)**s)) return false;
    while (isdigit((unsigned char)**s)) {
        unsigned d=(unsigned)(**s-'0');
        if (*n>(SIZE_MAX-d)/10) return false;
        *n=*n*10+d; ++*s;
    }
    return true;
}
static bool full_num(const char *s,size_t *n) { return parse_num(&s,n) && !*s; }

typedef enum { SA_NONE,SA_NUM,SA_LAST,SA_RE } AddrKind;
typedef struct { AddrKind kind; size_t num; BwStrBuf re; } Address;
typedef struct {
    Address a,b;
    bool neg, active, ended, global,nc,print;
    char op;
    size_t nth, jump;
    BwStrBuf pat,rep;
} SedCmd;
typedef struct { SedCmd *cmd; size_t n,cap; bool ere, quiet, stop; const BwStrBuf *last_re; bool last_nc; } Sed;
static void sed_free(Sed *s)
{
    for (size_t i=0;i<s->n;++i) {
        SedCmd *c=&s->cmd[i];
        bw_sb_destroy(&c->a.re); bw_sb_destroy(&c->b.re);
        bw_sb_destroy(&c->pat); bw_sb_destroy(&c->rep);
    }
    free(s->cmd);
}
static bool field(const char **p,char delim,bool keep_delim_escape,BwStrBuf *b)
{
    while (**p && **p!='\n') {
        char c=*(*p)++;
        if (c==delim) return bw_sb_reserve(b,0);
        if (c=='\\' && **p) {
            c=*(*p)++;
            if ((c!=delim || keep_delim_escape) && !bw_sb_push_char(b,'\\')) return false;
        }
        if (!bw_sb_push_char(b,c)) return false;
    }
    return false;
}
static bool regex_field(Sed *s,const char **p,char delim,BwStrBuf *b)
{
    bool meta=strchr(".*[^$",delim)!=NULL || (s->ere && strchr("(){}+?|",delim)!=NULL);
    return field(p,delim,meta,b);
}
static bool compile_re(Sed *s,BwStrBuf *b)
{
    if (!b->len) return true;
    if (!s->ere) {
        BwStrBuf translated={0};
        if (!bwtools_bre(b->data,&translated)) { bw_sb_destroy(&translated); return false; }
        bw_sb_destroy(b); *b=translated;
    }
    return bw_regex_ere_match(b->data,b->len,"",0,false,NULL,0,NULL)<BW_REGEX_ERR_SYNTAX;
}
static void spaces(const char **p) { while (**p==' ' || **p=='\t' || **p=='\r') ++*p; }
static bool address(Sed *s,const char **p,Address *a)
{
    spaces(p);
    if (isdigit((unsigned char)**p)) {
        a->kind=SA_NUM; return parse_num(p,&a->num) && a->num>0;
    }
    if (**p=='$') { ++*p; a->kind=SA_LAST; return true; }
    if (**p=='/' || **p=='\\') {
        char d=*(*p)++;
        if (d=='\\') { if (!**p || **p=='\n') return false; d=*(*p)++; }
        a->kind=SA_RE;
        return regex_field(s,p,d,&a->re) && compile_re(s,&a->re);
    }
    return true;
}
static SedCmd *sed_new(Sed *s)
{
    if (s->n>=1024) return NULL;
    if (s->n==s->cap) {
        size_t cap=s->cap?s->cap*2:16;
        SedCmd *p=realloc(s->cmd,cap*sizeof(*p));
        if (!p) return NULL;
        s->cmd=p; s->cap=cap;
    }
    SedCmd *c=&s->cmd[s->n++];
    memset(c,0,sizeof(*c)); return c;
}
static size_t groups(const char *p)
{
    size_t n=0,len=strlen(p);
    for (size_t i=0;i<len;++i) {
        if (p[i]=='\\' && p[i+1]) { ++i; continue; }
        if (p[i]=='[') {
            bool matched;
            size_t k=bw_class_match(p+i,len-i,0,false,false,&matched);
            if (k) { i+=k-1; continue; }
        }
        if (p[i]=='(') ++n;
    }
    return n;
}
static bool replacement_valid(SedCmd *c, const BwStrBuf *pattern)
{
    size_t ng=pattern->len ? groups(pattern->data) : 9;
    for (const char *p=c->rep.data;*p;++p) if (*p=='\\') {
        if (!*++p) return false;
        if (*p>='1' && *p<='9' && (size_t)(*p-'0')>ng) return false;
    }
    return true;
}
static bool compile_block(Sed *s,const char **p,unsigned depth)
{
    if (depth>64) return false;
    for (;;) {
        spaces(p);
        if (**p==';' || **p=='\n') { ++*p; continue; }
        if (!**p) return depth==0;
        if (**p=='}') { ++*p; return depth!=0; }
        size_t index=s->n;
        SedCmd *c=sed_new(s);
        if (!c || !address(s,p,&c->a)) return false;
        spaces(p);
        if (**p==',') {
            ++*p;
            if (c->a.kind==SA_NONE || !address(s,p,&c->b) || c->b.kind==SA_NONE) return false;
        }
        spaces(p);
        if (**p=='!') { c->neg=true; ++*p; spaces(p); }
        if (!**p) return false;
        c->op=*(*p)++;
        if (c->op=='{') {
            if (!compile_block(s,p,depth+1)) return false;
            s->cmd[index].jump=s->n;
            continue;
        }
        if (c->op=='s' || c->op=='y') {
            char d=**p;
            if (!d || d=='\n' || d=='\\') return false;
            ++*p;
            if (!(c->op=='s'?regex_field(s,p,d,&c->pat):field(p,d,false,&c->pat)) ||
                !field(p,d,c->op=='s' && d=='&',&c->rep)) return false;
            if (c->op=='s') {
                if (!compile_re(s,&c->pat) || !replacement_valid(c,&c->pat)) return false;
                while (**p && **p!=';' && **p!='\n' && **p!='}' && **p!=' ' && **p!='\t') {
                    char f=**p;
                    if (f=='g' && !c->global) { c->global=true; ++*p; }
                    else if (f=='p' && !c->print) { c->print=true; ++*p; }
                    else if ((f=='i'||f=='I') && !c->nc) { c->nc=true; ++*p; }
                    else if (isdigit((unsigned char)f) && !c->nth) {
                        if (!parse_num(p,&c->nth) || !c->nth) return false;
                    } else return false;
                }
            } else if (c->pat.len!=c->rep.len) return false;
        } else if (strchr("aic",c->op)) {
            spaces(p);
            if (**p=='\\') { ++*p; if (**p=='\n') ++*p; }
            while (**p && **p!='\n') {
                char x=*(*p)++;
                if (x=='\\' && **p) x=*(*p)++;
                if (!bw_sb_push_char(&c->rep,x)) return false;
            }
            if (!bw_sb_push_char(&c->rep,'\n')) return false;
        } else if (!strchr("pdq=",c->op)) return false;
        spaces(p);
        if (**p && **p!=';' && **p!='\n' && **p!='}') return false;
    }
}
/* 只记录实际执行过的模式，而非解析顺序。 */
static const BwStrBuf *effective_re(Tool *t, Sed *s, const BwStrBuf *p, bool nc)
{
    if (p->len) { s->last_re=p; s->last_nc=nc; }
    if (!s->last_re) diagnostic(t,NULL,"no previous regular expression",0);
    return s->last_re;
}
static bool rx_test(Tool *t,Sed *s,const BwStrBuf *p,const BwStrBuf *line)
{
    p=effective_re(t,s,p,false);
    if (!p) return false;
    BwRegexStatus st=bw_regex_ere_match(p->data,p->len,line->data,line->len,s->last_nc,NULL,0,NULL);
    if (st>=BW_REGEX_ERR_SYNTAX) diagnostic(t,NULL,"invalid regular expression or match limit exceeded",0);
    return st==BW_REGEX_MATCH;
}
static bool addr_test(Tool *t,Sed *s,Address *a,const BwStrBuf *line,size_t n,bool last)
{
    switch (a->kind) {
        case SA_NONE: return true;
        case SA_NUM: return a->num==n;
        case SA_LAST: return last;
        case SA_RE: return rx_test(t,s,&a->re,line);
    }
    return false;
}
static bool selected(Tool *t,Sed *s,SedCmd *c,const BwStrBuf *line,size_t n,bool last)
{
    bool yes;
    c->ended=false;
    if (c->b.kind==SA_NONE) yes=addr_test(t,s,&c->a,line,n,last);
    else if (c->active) {
        yes=true;
        if ((c->b.kind==SA_NUM && n>=c->b.num) || addr_test(t,s,&c->b,line,n,last)) {
            c->active=false; c->ended=true;
        }
    } else {
        yes=addr_test(t,s,&c->a,line,n,last);
        if (yes) {
            c->ended=(c->b.kind==SA_NUM && n>=c->b.num) || (c->b.kind==SA_LAST && last);
            c->active=!c->ended;
        }
    }
    if (yes && last) c->ended=true;
    return yes!=c->neg;
}
static bool append_replacement(BwStrBuf *b,SedCmd *c,const BwStrBuf *line,BwRegexGroup *g)
{
    for (size_t i=0;i<c->rep.len;++i) {
        char x=c->rep.data[i]; size_t k=SIZE_MAX;
        if (x=='&') k=0;
        else if (x=='\\' && i+1<c->rep.len) {
            x=c->rep.data[++i];
            if (x>='1' && x<='9') k=(size_t)(x-'0');
            else if (x=='n') x='\n';
        }
        if (k!=SIZE_MAX) {
            if (g[k].matched && !bw_sb_append(b,line->data+g[k].start,g[k].end-g[k].start)) return false;
        } else if (!bw_sb_push_char(b,x)) return false;
        if (b->len>FILE_LIMIT) return false;
    }
    return true;
}
static bool substitute(Tool *t,Sed *s,SedCmd *c,BwStrBuf *line,bool *changed)
{
    const BwStrBuf *pattern=effective_re(t,s,&c->pat,c->nc);
    if (!pattern || !replacement_valid(c,pattern)) {
        if (!t->failed) diagnostic(t,NULL,"invalid reference in substitution",0);
        return false;
    }
    BwStrBuf b={0};
    size_t off=0, copied=0, nth=0, previous_end=SIZE_MAX;
    bool ok=true;
    *changed=false;
    while (off<=line->len) {
        BwRegexGroup g[10];
        BwRegexStatus st=bwtools_regex_at(pattern->data,line->data,line->len,off,s->last_nc,g,10);
        if (st==BW_REGEX_NOMATCH) break;
        if (st!=BW_REGEX_MATCH) { diagnostic(t,NULL,"invalid regular expression or match limit exceeded",0); ok=false; break; }
        size_t start=g[0].start,end=g[0].end;
        bool valid=start!=end || start!=previous_end;
        if (valid) {
            ++nth;
            size_t target=c->nth?c->nth:1;
            if (nth==target || (c->global && nth>target)) {
                ok=bw_sb_append(&b,line->data+copied,start-copied) && append_replacement(&b,c,line,g);
                if (!ok || b.len>FILE_LIMIT) { ok=false; break; }
                copied=end; *changed=true;
                if (!c->global) break;
            }
        }
        previous_end=start!=end?end:SIZE_MAX;
        if (start==end) {
            if (end==line->len) break;
            uint32_t cp; off=end+bw_utf8_decode(line->data+end,line->len-end,&cp);
        } else off=end;
    }
    if (ok && *changed) {
        ok=bw_sb_append(&b,line->data+copied,line->len-copied) && b.len<=FILE_LIMIT;
        if (ok) { bw_sb_destroy(line); *line=b; b=(BwStrBuf){0}; }
    }
    bw_sb_destroy(&b);
    if (!ok && !t->failed) diagnostic(t,NULL,"substitution exceeds memory limit",0);
    return ok;
}
static bool sed_output(Tool *t,const BwStrBuf *b,bool newline)
{
    return emit(t,b->data,b->len) && (!newline || say(t,"\n"));
}
static bool sed_run(Tool *t,Sed *s,const Text *x,size_t *line_no,bool final)
{
    if (x->binary) { diagnostic(t,NULL,"NUL bytes in input are not supported",0); return false; }
    for (size_t i=0;i<x->n && !s->stop && !t->failed;++i) {
        BwStrBuf line={0}, after={0};
        BwSlice a=x->lines[i]; bool nl=a.len && a.data[a.len-1]=='\n', deleted=false;
        ++*line_no;
        bool ok=bw_sb_append(&line,a.data,a.len-(size_t)nl);
        for (size_t j=0;ok && j<s->n && !deleted && !s->stop && !t->failed;++j) {
            SedCmd *c=&s->cmd[j];
            bool select=selected(t,s,c,&line,*line_no,final && i+1==x->n);
            if (t->failed) break;
            if (!select) {
                if (c->op=='{') j=c->jump-1;
                continue;
            }
            switch (c->op) {
                case '{': break;
                case 'p': ok=sed_output(t,&line,nl); break;
                case 'd': deleted=true; break;
                case 'q': s->stop=true; break;
                case '=': {
                    BwStrBuf b={0}; ok=bw_sb_appendf(&b,"%zu\n",*line_no) && emit(t,b.data,b.len); bw_sb_destroy(&b); break;
                }
                case 's': {
                    bool change;
                    ok=substitute(t,s,c,&line,&change);
                    if (ok && change && c->print) ok=sed_output(t,&line,nl);
                    break;
                }
                case 'y':
                    for (size_t k=0;k<line.len;++k) {
                        const char *p=memchr(c->pat.data,line.data[k],c->pat.len);
                        if (p) line.data[k]=c->rep.data[p-c->pat.data];
                    }
                    break;
                case 'a': ok=bw_sb_append(&after,c->rep.data,c->rep.len); break;
                case 'i': ok=emit(t,c->rep.data,c->rep.len); break;
                case 'c':
                    if (c->b.kind==SA_NONE || c->ended || c->neg) ok=emit(t,c->rep.data,c->rep.len);
                    deleted=true; break;
            }
        }
        if (ok && !deleted && !s->quiet && !t->failed) ok=sed_output(t,&line,nl);
        if (ok && !t->failed && after.len) ok=emit(t,after.data,after.len);
        bw_sb_destroy(&line); bw_sb_destroy(&after);
        if (!ok) { if (!t->failed) diagnostic(t,NULL,"memory exhausted or write error",0); return false; }
    }
    return !t->failed;
}
static void reset_ranges(Sed *s)
{
    for (size_t i=0;i<s->n;++i) s->cmd[i].active=s->cmd[i].ended=false;
}
static BwFd *temp_for(Tool *t,const char *path,BwStrBuf *temp)
{
    BwStrBuf tmpl={0}; int err=0;
    BwFd *ok=bw_sb_appendf(&tmpl,"%s.bwtools.XXXXXX",path) ? bw_pal_mktemp_open(t->cwd,tmpl.data,temp,&err) : NULL;
    if (!ok) diagnostic(t,path,"cannot create temporary file",err);
    bw_sb_destroy(&tmpl); return ok;
}
static void remove_temp(Tool *t,BwStrBuf *temp)
{
    if (temp->len) (void)bw_pal_unlink(t->cwd,temp->data,false,NULL);
    bw_sb_destroy(temp);
}
static bool sed_inplace(Tool *t,Sed *s,const char *path,const char *suffix)
{
    Text x={0}; BwStrBuf temp={0}, backup={0};
    BwStat stat;
    bool ok=false; int err=0;
    if (!strcmp(path,"-") || !bw_pal_stat(t->cwd,path,false,&stat) || !stat.is_regular || stat.is_symlink) {
        diagnostic(t,path,"cannot edit non-regular file in place",0); goto done;
    }
    if (!text_read(t,path,&x)) goto done;
    Tool local=*t;
    local.out=temp_for(t,path,&temp);
    if (!local.out) { diagnostic(t,path,"cannot open temporary file",err); goto done; }
    reset_ranges(s);
    size_t no=0;
    bool wrote=sed_run(&local,s,&x,&no,true);
    bw_fd_release(local.out);
    if (!wrote) { t->failed=true; goto done; }
    if (*suffix && !bw_sb_appendf(&backup,"%s%s",path,suffix)) goto done;
    if (!bw_pal_replace_file(t->cwd,path,temp.data,*suffix?backup.data:NULL,&err)) {
        diagnostic(t,path,"cannot replace file",err); goto done;
    }
    bw_sb_clear(&temp); ok=true;
done:
    if (!ok && !t->failed) diagnostic(t,path,"in-place edit failed",0);
    remove_temp(t,&temp); bw_sb_destroy(&backup); text_free(&x);
    return ok;
}
int tool_sed(Tool *t,int argc,char **argv)
{
    Sed s={0}; BwStrBuf script={0};
    bool options=true, has_script=false;
    const char *suffix=NULL;
    int files=0;
    for (int i=0;i<argc;++i) {
        const char *a=argv[i];
        if (options && !strcmp(a, "--help")) { bw_sb_destroy(&script); return tool_help(t, "Usage: sed [-nEr] [-i[SUFFIX]] [-e SCRIPT] [SCRIPT] [FILE]...\n  -n suppress automatic printing; -E/-r extended regex; -i edit in place; -e script\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a,"--")) { options=false; continue; }
        if (options && a[0]=='-' && a[1]) {
            for (size_t j=1;a[j];++j) {
                char c=a[j];
                if (c=='n') s.quiet=true;
                else if (c=='E'||c=='r') s.ere=true;
                else if (c=='i') { suffix=a+j+1; break; }
                else if (c=='e') {
                    const char *v=a[j+1]?a+j+1:(++i<argc?argv[i]:NULL);
                    if (!v || !bw_sb_append_cstr(&script,v) || !bw_sb_push_char(&script,'\n')) goto syntax;
                    has_script=true; break;
                } else goto syntax;
            }
        } else argv[files++]=argv[i];
    }
    if (!has_script) {
        if (!files || !bw_sb_append_cstr(&script,argv[0])) goto syntax;
        --files; ++argv;
    }
    if (suffix && !files) goto syntax;
    if (!bw_sb_reserve(&script,0)) goto syntax;
    const char *p=script.data;
    if (!compile_block(&s,&p,0)) goto syntax;
    if (suffix) {
        for (int i=0;i<files && !s.stop;++i) if (!sed_inplace(t,&s,argv[i],suffix)) break;
    } else {
        size_t no=0;
        if (!files) { char *stdin_arg="-"; argv=&stdin_arg; /* 仅在本分支直接使用标准输入。 */
            Text x={0};
            if (text_read(t,argv[0],&x)) (void)sed_run(t,&s,&x,&no,true);
            text_free(&x);
        } else for (int i=0;i<files && !s.stop && !t->failed;++i) {
            Text x={0};
            if (text_read(t,argv[i],&x)) (void)sed_run(t,&s,&x,&no,i+1==files);
            text_free(&x);
        }
    }
    goto done;
syntax: diagnostic(t,NULL,"invalid option, command or script syntax",0);
done: sed_free(&s); bw_sb_destroy(&script); return t->failed?1:0;
}

typedef struct { bool quiet,nc,space,allspace,recursive; size_t context; } Diff;
typedef struct { BwSlice text; uint64_t hash; } Key;
typedef struct { char op; size_t a,b; } Edit;
static bool blank(unsigned char c) { return c!='\n' && isspace(c); }
static Key *keys(Tool *t,const Text *x,const Diff *d,BwStrBuf *storage)
{
    Key *k=calloc(x->n?x->n:1,sizeof(*k));
    if (!k || !bw_sb_reserve(storage,x->bytes.len)) { free(k); diagnostic(t,NULL,"memory exhausted",ENOMEM); return NULL; }
    for (size_t i=0;i<x->n;++i) {
        const char *s=x->lines[i].data; size_t n=x->lines[i].len,start=storage->len;
        bool nl=n && s[n-1]=='\n';
        if (nl) --n;
        if (d->space || d->allspace) while (n && blank((unsigned char)s[n-1])) --n;
        for (size_t j=0;j<n;++j) {
            unsigned char c=(unsigned char)s[j];
            if (blank(c) && (d->space || d->allspace)) {
                while (j+1<n && blank((unsigned char)s[j+1])) ++j;
                if (d->allspace) continue;
                c=' ';
            }
            if (d->nc) c=(unsigned char)tolower(c);
            if (!bw_sb_push_char(storage,(char)c)) goto fail;
        }
        if (nl && !bw_sb_push_char(storage,'\n')) goto fail;
        k[i].text=(BwSlice){storage->data+start,storage->len-start};
        uint64_t h=UINT64_C(1469598103934665603);
        for (size_t j=0;j<k[i].text.len;++j) h=(h^(unsigned char)k[i].text.data[j])*UINT64_C(1099511628211);
        k[i].hash=h;
    }
    return k;
fail: free(k); diagnostic(t,NULL,"memory exhausted",ENOMEM); return NULL;
}
static bool key_equal(Key a,Key b)
{
    return a.hash==b.hash && a.text.len==b.text.len && !memcmp(a.text.data,b.text.data,a.text.len);
}
static bool diff_message(Tool *t,const char *prefix,const char *a,const char *mid,const char *b,const char *end)
{
    return say(t,prefix)&&say(t,a)&&say(t,mid)&&say(t,b)&&say(t,end);
}
static bool diff_line(Tool *t,char op,BwSlice l)
{
    if (!emit(t,&op,1) || !emit(t,l.data,l.len)) return false;
    if (!l.len || l.data[l.len-1]!='\n') return say(t,"\n\\ No newline at end of file\n");
    return true;
}
static bool range_text(BwStrBuf *b,size_t start,size_t n)
{
    if (n==1) return bw_sb_appendf(b,"%zu",start+1);
    return bw_sb_appendf(b,"%zu,%zu",start+(n!=0),n);
}
static bool diff_hunk(Tool *t,const Text *a,const Text *b,const Edit *e,size_t lo,size_t hi)
{
    size_t ac=0,bc=0;
    for (size_t i=lo;i<hi;++i) { if (e[i].op!='+') ++ac; if (e[i].op!='-') ++bc; }
    BwStrBuf h={0};
    bool ok=bw_sb_append_cstr(&h,"@@ -") && range_text(&h,e[lo].a,ac) &&
        bw_sb_append_cstr(&h," +") && range_text(&h,e[lo].b,bc) &&
        bw_sb_append_cstr(&h," @@\n") && emit(t,h.data,h.len);
    bw_sb_destroy(&h);
    for (size_t i=lo;ok && i<hi;++i)
        ok=diff_line(t,e[i].op,e[i].op=='+'?b->lines[e[i].b]:a->lines[e[i].a]);
    return ok;
}
/* 去掉共同首尾后计算有界 LCS，矩阵只对真正变化区域分配。 */
static int diff_text(Tool *t,const Diff *d,const char *pa,const char *pb,const Text *a,const Text *b)
{
    if (a->bytes.len==b->bytes.len && !memcmp(a->bytes.data,b->bytes.data,a->bytes.len)) return 0;
    if (a->binary || b->binary) {
        diff_message(t,"Binary files ",pa," and ",pb," differ\n"); return 1;
    }
    BwStrBuf as={0},bs={0};
    Key *ak=keys(t,a,d,&as), *bk=keys(t,b,d,&bs);
    uint32_t *matrix=NULL;
    Edit *edits=NULL;
    int rc=2;
    if (!ak || !bk) goto done;
    size_t pre=0,suf=0;
    while (pre<a->n && pre<b->n && key_equal(ak[pre],bk[pre])) ++pre;
    if (pre==a->n && pre==b->n) { rc=0; goto done; }
    if (d->quiet) { diff_message(t,"Files ",pa," and ",pb," differ\n"); rc=1; goto done; }
    while (suf<a->n-pre && suf<b->n-pre && key_equal(ak[a->n-1-suf],bk[b->n-1-suf])) ++suf;
    size_t an=a->n-pre-suf,bn=b->n-pre-suf,cols=bn+1;
    if (an && bn) {
        if (an+1>LCS_LIMIT/cols) { diagnostic(t,NULL,"diff matrix exceeds limit",0); goto done; }
        matrix=calloc((an+1)*cols,sizeof(*matrix));
        if (!matrix) goto oom;
        for (size_t i=an;i--;) for (size_t j=bn;j--;) {
            uint32_t down=matrix[(i+1)*cols+j],right=matrix[i*cols+j+1];
            matrix[i*cols+j]=key_equal(ak[pre+i],bk[pre+j])?1+matrix[(i+1)*cols+j+1]:down>right?down:right;
        }
    }
    edits=malloc((a->n+b->n)*sizeof(*edits));
    if (!edits) goto oom;
    size_t na=0,nb=0,ne=0;
    while (na<pre) { edits[ne++]=(Edit){' ',na,nb}; ++na; ++nb; }
    while (na<pre+an || nb<pre+bn) {
        size_t i=na-pre,j=nb-pre;
        if (i<an && j<bn && key_equal(ak[na],bk[nb])) { edits[ne++]=(Edit){' ',na,nb}; ++na; ++nb; }
        else if (i<an && (j==bn || matrix[(i+1)*cols+j]>=matrix[i*cols+j+1])) { edits[ne++]=(Edit){'-',na,nb}; ++na; }
        else { edits[ne++]=(Edit){'+',na,nb}; ++nb; }
    }
    while (na<a->n && nb<b->n) { edits[ne++]=(Edit){' ',na,nb}; ++na; ++nb; }
    if (!diff_message(t,"--- ",pa,"\n+++ ",pb,"\n")) goto done;
    for (size_t k=0;k<ne;) {
        while (k<ne && edits[k].op==' ') ++k;
        if (k==ne) break;
        size_t lo=k>d->context?k-d->context:0,last=k++;
        while (k<ne) {
            if (edits[k].op!=' ') last=k;
            else if (k-last>2*d->context) {
                /* 若下一变化恰好相邻于两个上下文区，合并为同一块。 */
                if (k+1<ne && edits[k+1].op!=' ' && k-last==2*d->context) { ++k; continue; }
                break;
            }
            ++k;
        }
        size_t hi=last+1;
        if (ne-hi<d->context) hi=ne; else hi+=d->context;
        if (!diff_hunk(t,a,b,edits,lo,hi)) goto done;
        k=hi;
    }
    rc=1; goto done;
oom: diagnostic(t,NULL,"memory exhausted",ENOMEM);
done:
    free(matrix); free(edits); free(ak); free(bk); bw_sb_destroy(&as); bw_sb_destroy(&bs);
    return rc;
}
typedef struct { BwStrList names; bool failed; } DiffDir;
static bool diff_collect(const char *name,bool dir,void *ud)
{
    (void)dir;
    DiffDir *d=ud;
    if (!strcmp(name,".") || !strcmp(name,"..")) return true;
    if (!bw_strlist_push(&d->names,name,strlen(name))) { d->failed=true; return false; }
    return true;
}
static int dir_cmp(const void *a,const void *b) { return strcmp(*(char *const *)a,*(char *const *)b); }
static bool diff_dir_read(Tool *t,const char *p,DiffDir *d)
{
    if (!bw_pal_readdir(t->cwd,p,diff_collect,d) || d->failed) { diagnostic(t,p,"cannot read directory",0); return false; }
    if (d->names.count>1) qsort(d->names.items,d->names.count,sizeof(*d->names.items),dir_cmp);
    return true;
}
static int compare_path(Tool *t,const Diff *d,const char *a,const char *b,unsigned depth)
{
    BwStat sa={0},sb={0};
    bool stdin_a=!strcmp(a,"-"),stdin_b=!strcmp(b,"-");
    if ((!stdin_a && !bw_pal_stat(t->cwd,a,false,&sa)) || (!stdin_b && !bw_pal_stat(t->cwd,b,false,&sb))) {
        diagnostic(t,NULL,"cannot access comparison paths",0); return 2;
    }
    if (sa.is_symlink || sb.is_symlink) {
        diagnostic(t,NULL,"cannot follow symbolic links or junctions in comparison paths",0); return 2;
    }
    if (sa.is_dir && sb.is_dir) {
        if (depth>=64) { diagnostic(t,NULL,"recursion depth exceeded",0); return 2; }
        DiffDir ad={0},bd={0}; int rc=0;
        if (!diff_dir_read(t,a,&ad) || !diff_dir_read(t,b,&bd)) rc=2;
        else {
            size_t i=0,j=0;
            while (i<ad.names.count || j<bd.names.count) {
                const char *x=i<ad.names.count?ad.names.items[i]:NULL;
                const char *y=j<bd.names.count?bd.names.items[j]:NULL;
                int cmp=!x?1:!y?-1:strcmp(x,y);
                if (cmp) {
                    say(t,"Only in "); say(t,cmp<0?a:b); say(t,": "); say(t,cmp<0?x:y); say(t,"\n");
                    if (rc<1) rc=1;
                    if (cmp<0) ++i; else ++j;
                } else {
                    BwStrBuf ap={0},bp={0};
                    if (!join_path(&ap,a,x) || !join_path(&bp,b,y)) { diagnostic(t,NULL,"memory exhausted",ENOMEM); rc=2; }
                    else {
                        BwStat as,bs; int r;
                        if (!bw_pal_stat(t->cwd,ap.data,false,&as) || !bw_pal_stat(t->cwd,bp.data,false,&bs)) { diagnostic(t,x,"cannot access file",0); r=2; }
                        else if (!d->recursive && as.is_dir && bs.is_dir && !as.is_symlink && !bs.is_symlink) {
                            diff_message(t,"Common subdirectories: ",ap.data," and ",bp.data,"\n"); r=0;
                        } else r=compare_path(t,d,ap.data,bp.data,depth+1);
                        if (r>rc) rc=r;
                    }
                    bw_sb_destroy(&ap); bw_sb_destroy(&bp); ++i; ++j;
                }
            }
        }
        bw_strlist_destroy(&ad.names); bw_strlist_destroy(&bd.names); return rc;
    }
    if (!depth && ((sa.is_dir && sb.is_regular) || (sb.is_dir && sa.is_regular))) {
        const char *file=sa.is_dir?b:a, *base=file;
        for (const char *p=file;*p;++p) {
#ifdef _WIN32
            if (separator(*p)) base=p+1;
#else
            if (*p=='/') base=p+1;
#endif
        }
        BwStrBuf joined={0};
        int rc=2;
        if (join_path(&joined,sa.is_dir?a:b,base))
            rc=sa.is_dir?compare_path(t,d,joined.data,b,1):compare_path(t,d,a,joined.data,1);
        else diagnostic(t,NULL,"memory exhausted",ENOMEM);
        bw_sb_destroy(&joined); return rc;
    }
    if (sa.is_dir || sb.is_dir) {
        diff_message(t,"File ",a," and ",b," are of different types\n"); return 1;
    }
    if ((!stdin_a && !sa.is_regular) || (!stdin_b && !sb.is_regular)) {
        diagnostic(t,NULL,"only regular files or standard input are supported",0); return 2;
    }
    if (stdin_a && stdin_b) return 0;
    Text x={0},y={0};
    int rc=text_read(t,a,&x) && text_read(t,b,&y)?diff_text(t,d,a,b,&x,&y):2;
    text_free(&x); text_free(&y); return rc;
}
int tool_diff(Tool *t,int argc,char **argv)
{
    Diff d={.context=3}; bool options=true; int files=0;
    for (int i=0;i<argc;++i) {
        const char *a=argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: diff [OPTION]... FILE1 FILE2\n  -u unified; -U NUM context; -q brief; -i ignore case; -b/-w ignore space; -r recursive\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a,"--")) { options=false; continue; }
        if (options && a[0]=='-' && a[1]) {
            for (size_t k=1;a[k];++k) {
                switch (a[k]) {
                    case 'u': d.context=3; break;
                    case 'q': d.quiet=true; break;
                    case 'i': d.nc=true; break;
                    case 'b': d.space=true; break;
                    case 'w': d.allspace=true; break;
                    case 'r': d.recursive=true; break;
                    case 'U': {
                        const char *v=a[k+1]?a+k+1:(++i<argc?argv[i]:NULL);
                        if (!v || !full_num(v,&d.context) || d.context>LINE_LIMIT) goto syntax;
                        k=strlen(a)-1; break;
                    }
                    default: goto syntax;
                }
            }
        } else argv[files++]=argv[i];
    }
    if (files!=2) goto syntax;
    {
        int rc=compare_path(t,&d,argv[0],argv[1],0);
        return t->failed?2:rc;
    }
syntax: diagnostic(t,NULL,"invalid option or file operand",0); return 2;
}
