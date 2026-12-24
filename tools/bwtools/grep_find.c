#include "tools.h"
#include "expand/bw_regex.h"
#include "expand/bw_glob.h"
#include "expand/bw_pattern_internal.h"
#include "base/bw_utf8.h"
#include <ctype.h>

#define ARG_LIMIT 24576u
#define DATA_LIMIT (32u * 1024u * 1024u)

static bool number(const char *s, size_t *n)
{
    *n = 0;
    if (!*s) return false;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || *n > (SIZE_MAX - (unsigned)(*s-'0'))/10) return false;
        *n = *n * 10 + (unsigned)(*s-'0');
    }
    return true;
}

/* 两个搜索源文件共享 BRE 编译及偏移匹配，避免语义分叉。 */
bool bwtools_bre(const char *s, BwStrBuf *out)
{
    size_t len=strlen(s);
    bool branch=true, initial=true;
    for (size_t i=0;i<len;++i) {
        char c=s[i];
        if (c=='[') {
            bool ignored;
            size_t k=bw_class_match(s+i,len-i,0,false,false,&ignored);
            if (!k) return bw_sb_append(out,s+i,len-i);
            if (!bw_sb_append(out,s+i,k)) return false;
            i+=k-1;
            branch=initial=false;
            continue;
        }
        bool anchor=branch && c=='^';
        bool end=!s[i+1] || (s[i+1]=='\\' && (s[i+2]=='|' || s[i+2]==')'));
        bool restart=false;
        if (c=='\\' && s[i+1]) {
            c=s[++i];
            restart=c=='(' || c=='|';
            if (!strchr("(){}+?|",c) && !bw_sb_push_char(out,'\\')) return false;
        } else if (strchr("(){}+?|",c) || (c=='*' && initial) ||
                   (c=='^' && !branch) || (c=='$' && !end)) {
            if (!bw_sb_push_char(out,'\\')) return false;
        }
        if (!bw_sb_push_char(out,c)) return false;
        branch=restart;
        initial=restart || anchor;
    }
    return bw_sb_reserve(out,0);
}

typedef enum { GREP_BINARY, GREP_SKIP, GREP_TEXT } BinaryMode;
typedef struct {
    BwFd *fd;
    unsigned char buf[8192];
    size_t pos,len;
    BinaryMode mode;
    bool binary,silent,oversize;
} Reader;

static int next_line(Tool *t, Reader *r, const char *path, BwStrBuf *line, bool *more)
{
    bw_sb_clear(line);
    if (more) *more=false;
    for (;;) {
        if (r->pos==r->len) {
            ptrdiff_t got=bw_fd_read(r->fd,r->buf,sizeof(r->buf),NULL);
            if (got<0) {
                if (r->silent) t->failed=true;
                else diagnostic(t,path,"read error",0);
                return -1;
            }
            if (!got) {
                if (r->oversize && !r->binary) goto too_long;
                r->oversize=false;
                return line->len!=0;
            }
            r->pos=0; r->len=(size_t)got;
            if (r->mode!=GREP_TEXT && memchr(r->buf,0,r->len)) {
                r->binary=true;
                if (r->mode==GREP_SKIP) return 0;
            }
        }
        unsigned char *p=r->buf+r->pos;
        size_t n=r->len-r->pos;
        unsigned char *end=NULL;
        if (r->binary) {
            for (size_t i=0;i<n;++i)
                if (!p[i] || p[i]=='\n') { end=p+i; break; }
        } else end=memchr(p,'\n',n);
        if (end) n=(size_t)(end-p)+1;
        if (n>DATA_LIMIT-line->len) {
            if (r->mode==GREP_TEXT) goto too_long;
            /* An oversized record may still turn out to be binary. Stream chunks
             * until a NUL, newline or EOF determines the record boundary. */
            r->oversize=true;
            if (more) *more=true;
            return 1;
        }
        if (end && r->oversize && !r->binary) goto too_long;
        if (!bw_sb_append(line,p,n)) {
            diagnostic(t,path,"memory exhausted",ENOMEM); return -1;
        }
        r->pos+=n;
        if (end) {
            r->oversize=false;
            return 1;
        }
        if (more && (r->binary || r->oversize) && line->len>=1024u*1024u) {
            *more=true;
            return 1;
        }
    }
too_long:
    diagnostic(t,path,"line exceeds memory limit",0); return -1;
}

typedef struct { const char *value; char kind; } Argument;
typedef struct { BwRegex *rx; char *raw; } Pattern;
typedef struct {
    bool ere, fixed, nc, invert, line_no, count, list, unlist, quiet, only, word, whole;
    bool recursive, follow, matched, context, context_output, silent;
    int prefix;
    BinaryMode mode;
    size_t max, before, after;
    Argument *rules;
    size_t rule_count;
    Pattern *patterns;
    size_t count_patterns,capacity;
    BwRegexScratch scratch;
    BwFileId ancestors[64];
} Grep;

static bool stopped(const Tool *t,const Grep *g)
{
    return t->output_failed || (g->quiet && g->matched);
}

static int grep_match(Tool *t,Grep *g,const char *s,size_t n,size_t off,BwRegexGroup *best)
{
    bool found=false;
    for (size_t i=0;i<g->count_patterns;++i) {
        Pattern *p=&g->patterns[i];
        BwRegexError error;
        BwRegexGroup m={0};
        BwRegexStatus st=bw_regex_exec(p->rx,&g->scratch,s,n,off,best?&m:NULL,1,&error);
        if (st==BW_REGEX_NOMATCH) continue;
        if (st!=BW_REGEX_MATCH) { diagnostic(t,p->raw,bw_regex_message(error),0); return -1; }
        if (!best) return 1;
        if (!found || m.start<best->start || (m.start==best->start && m.end>best->end)) *best=m;
        found=true;
    }
    return found;
}

static void notice(Tool *t,const char *path,const char *message)
{
    BwStrBuf b={0};
    if (bw_sb_appendf(&b,"grep: %s: %s\n",path,message)) {
        size_t off=0;
        while (off<b.len) {
            ptrdiff_t n=bw_fd_write(t->err,b.data+off,b.len-off,NULL);
            if (n<=0) break;
            off+=(size_t)n;
        }
    }
    bw_sb_destroy(&b);
}

static void grep_output(Tool *t, Grep *g, const char *path, bool pref,
                        size_t no, bool match, const char *s, size_t n)
{
    char sep = match ? ':' : '-';
    BwStrBuf b={0};
    bool ok = (!pref || (bw_sb_append_cstr(&b,path)&&bw_sb_push_char(&b,sep))) &&
              (!g->line_no || bw_sb_appendf(&b,"%zu%c",no,sep));
    if (ok) { emit(t,b.data,b.len); emit(t,s,n); if (!n || s[n-1]!='\n') say(t,"\n"); }
    else diagnostic(t,path,"memory exhausted",ENOMEM);
    bw_sb_destroy(&b);
}

static void grep_file(Tool *t, Grep *g, const char *path, bool prefix)
{
    BwFd *fd;
    if (!strcmp(path,"-")) { fd=bw_fd_retain(t->in); path="(standard input)"; }
    else fd=bw_fd_open_raw(t->cwd,path,BW_OPEN_READ,NULL);
    if (!fd) {
        if (g->silent) t->failed=true;
        else diagnostic(t,path,"cannot open",0);
        return;
    }
    if (!g->quiet && bw_fd_same_file(fd,t->out)) {
        diagnostic(t,path,"input file is also the output",0);
        bw_fd_release(fd); return;
    }
    Reader r={.fd=fd,.mode=g->mode,.silent=g->silent};
    BwStrBuf line={0};
    bool context=!(g->only || g->quiet || g->list || g->unlist || g->count);
    size_t before=context?g->before:0,after=context?g->after:0;
    BwStrBuf *ring=before ? calloc(before,sizeof(*ring)) : NULL;
    BwRegexStream **streams=NULL;
    size_t no=0, hits=0, last=0, until=0, ring_bytes=0;
    bool streaming=false, stream_matched=false;
    int read_status=0;
    if (before && !ring) { diagnostic(t,path,"memory exhausted",ENOMEM); goto done; }
    for (;;) {
        if (t->output_failed || !(hits<g->max || no<until)) break;
        bool more=false;
        read_status=next_line(t,&r,path,&line,&more);
        if (read_status<=0) {
            if (read_status==0 && streaming && !(r.binary && g->mode==GREP_SKIP)) {
                /* EOF closed an in-flight streamed record with 0 trailing bytes. */
                for (size_t i=0;i<g->count_patterns && !stream_matched;++i)
                    if (bw_regex_stream_feed(streams[i],"",0,true)==BW_REGEX_MATCH) stream_matched=true;
                streaming=false;
                bool selected=hits<g->max && (stream_matched!=g->invert);
                if (selected) {
                    ++hits;
                    if (!g->quiet && !g->list && !g->unlist && !g->count && r.binary)
                        notice(t,path,"binary file matches");
                }
            }
            break;
        }
        size_t n=line.len;
        if (!more && n && (line.data[n-1]=='\n' || (r.binary && !line.data[n-1]))) --n;
        if ((r.binary || r.oversize) && ring) {
            for (size_t i=0;i<before;++i) bw_sb_destroy(&ring[i]);
            free(ring); ring=NULL; before=0;
        }
        if (r.binary || r.oversize) until=0;
        int found=0;
        if (streaming || more) {
            if (!streaming) {
                if (!streams && g->count_patterns) {
                    streams=calloc(g->count_patterns,sizeof(*streams));
                    if (!streams) { diagnostic(t,path,"memory exhausted",ENOMEM); read_status=-1; break; }
                    for (size_t i=0;i<g->count_patterns;++i) {
                        streams[i]=bw_regex_stream_new(g->patterns[i].rx);
                        if (!streams[i]) { diagnostic(t,path,"memory exhausted",ENOMEM); read_status=-1; break; }
                    }
                    if (read_status<0) break;
                }
                for (size_t i=0;i<g->count_patterns;++i) bw_regex_stream_reset(streams[i]);
                streaming=true;
                stream_matched=false;
            }
            for (size_t i=0;i<g->count_patterns && !stream_matched;++i)
                if (bw_regex_stream_feed(streams[i],line.data,n,!more)==BW_REGEX_MATCH)
                    stream_matched=true;
            if (more) {
                if (r.binary && stream_matched && !g->invert && !g->count) {
                    ++hits;
                    streaming=false;
                    if (!g->quiet && !g->list && !g->unlist) notice(t,path,"binary file matches");
                    break;
                }
                continue;
            }
            streaming=false;
            found=stream_matched?1:0;
        } else {
            ++no;
            BwRegexGroup m={0};
            found=hits<g->max ? grep_match(t,g,line.data,n,0,g->only && !g->invert && !r.binary?&m:NULL) : 0;
            if (found<0) { read_status=-1; break; }
            bool selected=hits<g->max && ((found!=0)!=g->invert);
            if (selected) {
                ++hits;
                if (g->quiet || g->list || g->unlist) break;
                if (g->count) continue;
                if (r.binary) { notice(t,path,"binary file matches"); break; }
                if (g->only) {
                    if (!g->invert) {
                        while (found>0 && !t->output_failed) {
                            if (m.end>m.start) grep_output(t,g,path,prefix,no,true,line.data+m.start,m.end-m.start);
                            size_t off=m.end;
                            if (m.start==m.end) {
                                if (off==n) break;
                                uint32_t cp; off+=bw_utf8_decode(line.data+off,n-off,&cp);
                            }
                            if (off>n || t->output_failed) break;
                            found=grep_match(t,g,line.data,n,off,&m);
                        }
                    }
                    continue;
                }
                size_t first=no>before ? no-before : 1;
                if (g->context && ((!last && g->context_output) || (last && first>last+1))) say(t,"--\n");
                if (g->context) g->context_output=true;
                if (first<=last) first=last+1;
                for (size_t k=first;k<no && !t->output_failed;++k) {
                    BwStrBuf *b=&ring[(k-1)%before];
                    grep_output(t,g,path,prefix,k,false,b->data,b->len);
                }
                if (t->output_failed) break;
                grep_output(t,g,path,prefix,no,true,line.data,line.len);
                last=no; until=no+after;
            } else if (no<=until && !g->count && !g->only) {
                grep_output(t,g,path,prefix,no,false,line.data,line.len); last=no;
            }
            if (t->output_failed) break;
            if (r.binary) continue;
            if (before) {
                BwStrBuf *b=&ring[(no-1)%before];
                ring_bytes-=b->cap;
                bw_sb_destroy(b);
                if (line.len>DATA_LIMIT-ring_bytes || !bw_sb_append(b,line.data,line.len) ||
                    b->cap>DATA_LIMIT-ring_bytes) { diagnostic(t,path,"context buffer exceeds memory limit",0); break; }
                ring_bytes+=b->cap;
            }
            continue;
        }
        ++no;
        bool selected=hits<g->max && ((found!=0)!=g->invert);
        if (selected) {
            ++hits;
            if (g->quiet || g->list || g->unlist) break;
            if (g->count) continue;
            notice(t,path,"binary file matches");
            break;
        }
    }
    if (r.binary && g->mode==GREP_SKIP) hits=0;
    if (hits) g->matched=true;
    if (!g->quiet && !t->output_failed && read_status>=0) {
        if ((g->list && hits) || (g->unlist && !hits)) { say(t,path); say(t,"\n"); }
        else if (g->count && !g->list && !g->unlist) {
            BwStrBuf b={0};
            if ((!prefix || bw_sb_appendf(&b,"%s:",path)) && bw_sb_appendf(&b,"%zu\n",hits)) emit(t,b.data,b.len);
            else diagnostic(t,path,"memory exhausted",ENOMEM);
            bw_sb_destroy(&b);
        }
    }
done:
    if (streams) {
        for (size_t i=0;i<g->count_patterns;++i) bw_regex_stream_free(streams[i]);
        free(streams);
    }
    if (ring) for (size_t i=0;i<before;++i) bw_sb_destroy(&ring[i]);
    free(ring); bw_sb_destroy(&line); bw_fd_release(fd);
}

typedef struct { BwStrList names; bool failed; } Directory;
static bool collect_name(const char *name, bool dir, void *ud)
{
    (void)dir;
    Directory *d=ud;
    if (!strcmp(name,".") || !strcmp(name,"..")) return true;
    if (!bw_strlist_push(&d->names,name,strlen(name))) { d->failed=true; return false; }
    return true;
}
static bool directory(Tool *t, const char *path, Directory *d)
{
    if (!bw_pal_readdir(t->cwd,path,collect_name,d) || d->failed) {
        diagnostic(t,path,"cannot read directory",0); return false;
    }
    return true;
}

/* find/grep 输出优先保留 POSIX '/'，仅在输入路径显式含 '\' 且不含 '/' 时沿用 '\'，避免管道给 xargs 被当成转义符吞掉。 */
static bool join_walk_path(BwStrBuf *out, const char *dir, const char *name)
{
    bw_sb_clear(out);
#ifdef _WIN32
    char slash = (strchr(dir, '\\') && !strchr(dir, '/')) ? '\\' : '/';
    bool has_sep = *dir && separator(dir[strlen(dir) - 1]);
#else
    char slash = '/';
    bool has_sep = *dir && dir[strlen(dir) - 1] == '/';
#endif
    return bw_sb_append_cstr(out, dir) &&
        (!*dir || has_sep || bw_sb_push_char(out, slash)) &&
        bw_sb_append_cstr(out, name);
}
static bool match_rule_path(const char *pat,const char *path,size_t len,bool suffixes)
{
    size_t plen=strlen(pat);
    if (!suffixes) {
        size_t base=len;
        while (base && !separator(path[base-1])) --base;
        return bw_pattern_match(pat,plen,path+base,len-base,false);
    }
    BwStrBuf norm={0};
    const char *s=path;
#ifdef _WIN32
    if (memchr(path,'\\',len) && bw_sb_append(&norm,path,len)) {
        for (size_t i=0;i<norm.len;++i) if (norm.data[i]=='\\') norm.data[i]='/';
        s=norm.data;
    }
#endif
    bool matched=false;
    for (size_t off=0;off<len;) {
        if (bw_pattern_match(pat,plen,s+off,len-off,false)) { matched=true; break; }
        while (off<len && !separator(s[off])) ++off;
        while (off<len && separator(s[off])) ++off;
    }
    bw_sb_destroy(&norm);
    return matched;
}
static bool allowed(const Grep *g,const char *path,bool dir,bool explicit_operand)
{
    size_t len=strlen(path);
    while (len>1 && separator(path[len-1])) --len;
    bool keep=true,first=true;
    for (size_t i=0;i<g->rule_count;++i) {
        Argument rule=g->rules[i];
        if ((rule.kind=='D')!=dir) continue;
        if (first) { keep=rule.kind!='J'; first=false; }
        if (match_rule_path(rule.value,path,len,!dir && explicit_operand))
            keep=rule.kind=='J';
    }
    return keep;
}

static void grep_walk(Tool *t,Grep *g,const char *path,bool prefix,unsigned depth)
{
    BwStat st;
    BwFileId id;
    if (!strcmp(path,"-")) { grep_file(t,g,path,prefix); return; }
    if (!bw_pal_walk_stat(t->cwd,path,!g->recursive || g->follow,&st,&id)) {
        if (g->silent) t->failed=true;
        else diagnostic(t,path,"cannot access file",0);
        return;
    }
    if (st.is_symlink || !allowed(g,path,st.is_dir,depth==0)) return;
    if (!st.is_dir) {
        if (!depth || st.is_regular) grep_file(t,g,path,prefix);
        return;
    }
    for (unsigned i=0;i<depth;++i) {
        if (id.device==g->ancestors[i].device && id.index==g->ancestors[i].index) {
            if (!g->silent) notice(t,path,"recursive directory loop");
            return;
        }
    }
    if (!g->recursive || depth>=64) {
        if (g->silent) t->failed=true;
        else diagnostic(t,path,g->recursive?"recursion depth exceeded":"is a directory",0);
        return;
    }
    g->ancestors[depth]=id;
    Directory d={0};
    if (!bw_pal_readdir(t->cwd,path,collect_name,&d) || d.failed) {
        if (d.failed) diagnostic(t,path,"memory exhausted",ENOMEM);
        else if (g->silent) t->failed=true;
        else diagnostic(t,path,"cannot read directory",0);
    } else for (size_t i=0;i<d.names.count && !stopped(t,g);++i) {
        BwStrBuf child={0};
        if (!join_walk_path(&child,path,d.names.items[i])) diagnostic(t,path,"memory exhausted",ENOMEM);
        else grep_walk(t,g,child.data,g->prefix>=0,depth+1);
        bw_sb_destroy(&child);
    }
    bw_strlist_destroy(&d.names);
}

static bool add_pattern(Tool *t,Grep *g,const char *s,size_t len,const char *path,size_t line)
{
    BwStrBuf raw={0},bre={0},where={0};
    bool ok=false;
    if (g->count_patterns==g->capacity) {
        size_t cap=g->capacity?g->capacity*2:8;
        if (cap>SIZE_MAX/sizeof(Pattern)) goto oom;
        Pattern *p=realloc(g->patterns,cap*sizeof(*p));
        if (!p) goto oom;
        g->patterns=p; g->capacity=cap;
    }
    if (path && !bw_sb_appendf(&where,"%s:%zu",path,line)) goto oom;
    if (memchr(s,0,len)) { diagnostic(t,where.data,"NUL byte in pattern file",0); goto done; }
    if (!bw_sb_append(&raw,s,len)) goto oom;
    const BwStrBuf *pat=&raw;
    if (!g->fixed && !g->ere) {
        if (!bwtools_bre(raw.data,&bre)) goto oom;
        pat=&bre;
    }
    unsigned flags=(g->fixed?BW_RX_FIXED:0u) | (g->nc?BW_RX_ICASE:0u) |
                   (g->whole?BW_RX_LINE:g->word?BW_RX_WORD:0u);
    BwRegexError error;
    BwRegex *rx=bw_regex_compile(pat->data,pat->len,flags,&error);
    if (!rx) {
        if (path && !bw_sb_appendf(&where,": %s",raw.data)) goto oom;
        diagnostic(t,path?where.data:raw.data,bw_regex_message(error),0);
        goto done;
    }
    g->patterns[g->count_patterns++]=(Pattern){rx,bw_sb_detach(&raw,NULL)};
    ok=true;
    goto done;
oom:
    diagnostic(t,NULL,"memory exhausted",ENOMEM);
done:
    bw_sb_destroy(&where); bw_sb_destroy(&raw); bw_sb_destroy(&bre);
    return ok;
}

static bool load_patterns(Tool *t,Grep *g,Argument source)
{
    const char *s=source.value;
    if (source.kind=='e') {
        for (;;) {
            const char *end=strchr(s,'\n');
            if (!add_pattern(t,g,s,end?(size_t)(end-s):strlen(s),NULL,0)) return false;
            if (!end) break;
            s=end+1;
        }
        return true;
    }
    Reader r={.fd=input(t,s),.mode=GREP_TEXT};
    if (!r.fd) return false;
    BwStrBuf line={0};
    size_t no=0;
    int status;
    while ((status=next_line(t,&r,s,&line,NULL))>0) {
        size_t n=line.len;
        if (n && line.data[n-1]=='\n') --n;
        if (n && line.data[n-1]=='\r') --n;
        if (!add_pattern(t,g,line.data,n,s,++no)) break;
    }
    bw_sb_destroy(&line); bw_fd_release(r.fd);
    return status==0;
}

static char long_option(const char *arg,const char **value)
{
    static const Argument options[]={
        {"extended-regexp",'E'},{"fixed-strings",'F'},{"basic-regexp",'G'},
        {"ignore-case",'i'},{"invert-match",'v'},{"word-regexp",'w'},{"line-regexp",'x'},
        {"line-number",'n'},{"with-filename",'H'},{"no-filename",'h'},{"only-matching",'o'},
        {"count",'c'},{"files-with-matches",'l'},{"files-without-match",'L'},{"quiet",'q'},
        {"silent",'q'},{"recursive",'r'},{"dereference-recursive",'R'},{"no-messages",'s'},
        {"text",'a'},{"max-count",'m'},{"regexp",'e'},{"file",'f'},{"after-context",'A'},
        {"before-context",'B'},{"context",'C'},{"binary-files",'Y'},{"include",'J'},
        {"exclude",'K'},{"exclude-dir",'D'},{"color",'T'},{"colour",'T'}
    };
    size_t n=strcspn(arg,"=");
    if (arg[n]) *value=arg+n+1;
    for (size_t i=0;i<sizeof(options)/sizeof(*options);++i)
        if (strlen(options[i].value)==n && !memcmp(options[i].value,arg,n)) return options[i].kind;
    return 0;
}

static const char grep_help[]=
    "Usage: grep [OPTION]... PATTERN [FILE]...\n"
    "  -G --basic-regexp (default)   -E --extended-regexp   -F --fixed-strings\n"
    "  -e --regexp=PATTERN   -f --file=FILE (one pattern per line, - for stdin)\n"
    "  -i --ignore-case   -v --invert-match   -w --word-regexp   -x --line-regexp\n"
    "  -n --line-number   -H --with-filename  -h --no-filename   -o --only-matching\n"
    "  -c --count   -l --files-with-matches   -L --files-without-match\n"
    "  -q --quiet --silent   -s --no-messages   -m --max-count=N\n"
    "  -A --after-context=N   -B --before-context=N   -C --context=N\n"
    "  -r --recursive   -R --dereference-recursive\n"
    "  --include=GLOB   --exclude=GLOB   --exclude-dir=GLOB\n"
    "  -a --text   -I skip binary files   --binary-files=binary|text|without-match\n"
    "  --color=never|auto (also --colour, both produce plain output)\n"
    "  --help  display this help and exit\n";

int tool_grep(Tool *t,int argc,char **argv)
{
    Grep g={.max=SIZE_MAX};
    bool opts=true,explicit_a=false,explicit_b=false;
    int files=0,result=2;
    size_t sources=0;
    Argument *source=calloc((size_t)argc+1,sizeof(*source));
    g.rules=calloc((size_t)argc+1,sizeof(*g.rules));
    if (!source || !g.rules) { diagnostic(t,NULL,"memory exhausted",ENOMEM); goto done; }
    for (int i=0;i<argc;++i) {
        const char *a=argv[i];
        if (!opts || a[0]!='-' || !a[1]) { argv[files++]=argv[i]; continue; }
        if (!strcmp(a,"--")) { opts=false; continue; }
        if (!strcmp(a,"--help")) { result=tool_help(t,grep_help); goto done; }
        bool lng=a[1]=='-';
        for (size_t k=1;a[k];++k) {
            const char *v=NULL;
            char c=lng?long_option(a+2,&v):a[k];
            if (!c || (!lng && strchr("YJKDT",c))) goto invalid;
            bool takes=strchr("efmABCYJKDT",c)!=NULL;
            if (v && !takes) { diagnostic(t,a,"option does not take an argument",0); goto done; }
            if (takes && !v) {
                if (!lng && a[k+1]) v=a+k+1;
                else if (++i<argc) v=argv[i];
                else { diagnostic(t,a,"option requires an argument",0); goto done; }
            }
            switch (c) {
            case 'G': case 'E': case 'F': g.ere=c=='E'; g.fixed=c=='F'; break;
            case 'i': g.nc=true; break;
            case 'v': g.invert=true; break;
            case 'n': g.line_no=true; break;
            case 'c': g.count=true; break;
            case 'l': case 'L': g.list=c=='l'; g.unlist=c=='L'; break;
            case 'q': g.quiet=true; break;
            case 's': g.silent=true; break;
            case 'h': case 'H': g.prefix=c=='h'?-1:1; break;
            case 'o': g.only=true; break;
            case 'w': g.word=true; break;
            case 'x': g.whole=true; break;
            case 'r': case 'R': g.recursive=true; g.follow=c=='R'; break;
            case 'I': g.mode=GREP_SKIP; break;
            case 'a': g.mode=GREP_TEXT; break;
            case 'Y':
                if (!strcmp(v,"binary")) g.mode=GREP_BINARY;
                else if (!strcmp(v,"text")) g.mode=GREP_TEXT;
                else if (!strcmp(v,"without-match")) g.mode=GREP_SKIP;
                else { diagnostic(t,v,"invalid binary file mode",0); goto done; }
                break;
            case 'T':
                if (strcmp(v,"auto") && strcmp(v,"never")) {
                    diagnostic(t,v,"unsupported color mode",0); goto done;
                }
                break;
            case 'D': case 'J': case 'K': g.rules[g.rule_count++]=(Argument){v,c}; break;
            case 'e': case 'f': source[sources++]=(Argument){v,c}; break;
            case 'm': case 'A': case 'B': case 'C': {
                size_t num;
                if (!number(v,&num) || (c!='m' && num>100000)) {
                    diagnostic(t,v,c=='m'?"invalid max count":"invalid context length",0); goto done;
                }
                if (c=='m') g.max=num;
                else {
                    g.context=true;
                    if (c=='A') explicit_a=true;
                    if (c=='B') explicit_b=true;
                    if (c=='A' || (c=='C' && !explicit_a)) g.after=num;
                    if (c=='B' || (c=='C' && !explicit_b)) g.before=num;
                }
                break;
            }
            default:
invalid:
                diagnostic(t,a,"invalid option",0); goto done;
            }
            if (takes || lng) break;
        }
    }
    if (!sources) {
        if (!files) { diagnostic(t,NULL,"missing pattern operand",0); goto done; }
        source[sources++]=(Argument){*argv++,'e'}; --files;
    }
    for (size_t i=0;i<sources;++i) if (!load_patterns(t,&g,source[i])) goto done;
    if (!g.max) { result=1; goto done; }
    if (!files) grep_walk(t,&g,g.recursive?".":"-",g.prefix>0,0);
    for (int i=0;i<files && !stopped(t,&g);++i)
        grep_walk(t,&g,argv[i],g.prefix>0 || (!g.prefix && files>1),0);
    result=g.quiet && g.matched?0:t->failed?2:g.matched?0:1;
done:
    for (size_t i=0;i<g.count_patterns;++i) {
        bw_regex_free(g.patterns[i].rx); free(g.patterns[i].raw);
    }
    free(g.patterns); free(source); free(g.rules);
    bw_regex_scratch_destroy(&g.scratch);
    return result;
}

typedef struct { BwEnvKV *items; size_t n; bool failed; } Environment;
static char *copy_bytes(const char *p, size_t n)
{
    char *s=malloc(n+1);
    if (s) { memcpy(s,p,n); s[n]=0; }
    return s;
}
static void env_add(const char *k,size_t kn,const char *v,size_t vn,void *ud)
{
    Environment *e=ud;
    if (e->failed) return;
    BwEnvKV *p=realloc(e->items,(e->n+1)*sizeof(*p));
    if (!p) { e->failed=true; return; }
    e->items=p;
    char *key=copy_bytes(k,kn), *val=copy_bytes(v,vn);
    if (!key || !val) { free(key); free(val); e->failed=true; return; }
    p[e->n++]=(BwEnvKV){key,kn,val,vn};
}
static bool env_key_equal(const char *a, const char *b)
{
#ifdef _WIN32
    while (*a && *b && tolower((unsigned char)*a)==tolower((unsigned char)*b)) { ++a; ++b; }
    return !*a && !*b;
#else
    return !strcmp(a,b);
#endif
}
static const char *env_get(Environment *e,const char *key)
{
    for (size_t i=0;i<e->n;++i) if (env_key_equal(e->items[i].name,key)) return e->items[i].value;
    return NULL;
}
static void env_destroy(Environment *e)
{
    for (size_t i=0;i<e->n;++i) { free((void *)e->items[i].name); free((void *)e->items[i].value); }
    free(e->items);
}

/* 按 UCRT 引号规则计入转义与参数间隔；UTF-8 字节计数保守覆盖 UTF-16。 */
static size_t arg_cost(const char *s)
{
    size_t n=strlen(s);
    if (n>ARG_LIMIT) return ARG_LIMIT+1;
    size_t cost=n+1;
    if (!n || strpbrk(s," \t\"")) {
        cost+=2;
        size_t slash=0;
        for (;*s;++s) {
            if (*s=='\\') ++slash;
            else {
                if (*s=='"') cost+=slash+1;
                slash=0;
            }
        }
        cost+=slash;
    }
    return cost;
}
static size_t args_cost(char **a,size_t n)
{
    size_t sum=0;
    for (size_t i=0;i<n;++i) {
        size_t k=arg_cost(a[i]);
        if (k>ARG_LIMIT || sum>ARG_LIMIT-k) return ARG_LIMIT+1;
        sum+=k;
    }
    return sum;
}
static int execute(Tool *t,char **a,size_t n,bool echo_fallback,bool empty_stdin)
{
    Environment env={0};
    bw_pal_iter_host_env(env_add,&env);
    BwStrBuf exe={0}, interp={0}, arg={0};
    int err=0, rc=126;
    BwFd *empty=NULL;
    const char **actual=NULL;
    if (env.failed) { diagnostic(t,a[0],"environment memory exhausted",ENOMEM); goto done; }
    BwExeKind kind=bw_pal_find_exe(t->cwd,a[0],env_get(&env,"PATH"),env_get(&env,"PATHEXT"),&exe,&interp,&arg,&err);
    if (!kind) {
        if (echo_fallback && err==ENOENT) {
            for (size_t i=1;i<n;++i) { if (i>1) say(t," "); say(t,a[i]); }
            say(t,"\n"); rc=t->output_failed?1:0;
        } else { diagnostic(t,a[0],"cannot locate executable",err); rc=err==ENOENT?127:126; }
        goto done;
    }
    if (kind==BW_EXE_BATCH) {
        /* cmd 前缀、外层引号和每个参数的成对引号均计费。 */
        size_t cost=exe.len+128;
        for (size_t i=1;i<n && cost<=7000;++i) {
            size_t len=strlen(a[i]);
            if (len>7000-cost || 3>7000-cost-len) cost=7001;
            else cost+=len+3;
        }
        if (cost>7000) { rc=-2; goto done; }
    }
    if (empty_stdin) {
        empty=bw_fd_temp_readonly("",0,&err);
        if (!empty) { diagnostic(t,a[0],"cannot create empty input",err); goto done; }
    }
#ifdef _WIN32
    if (kind==BW_EXE_SHEBANG) {
        BwStrBuf ip={0}, ii={0}, ia={0};
        BwExeKind ik=bw_pal_find_exe(t->cwd,interp.data,env_get(&env,"PATH"),env_get(&env,"PATHEXT"),&ip,&ii,&ia,&err);
        if (ik!=BW_EXE_NATIVE) {
            diagnostic(t,a[0],"cannot locate script interpreter",err);
            bw_sb_destroy(&ip); bw_sb_destroy(&ii); bw_sb_destroy(&ia); goto done;
        }
        size_t m=n+1+(arg.len!=0);
        actual=calloc(m,sizeof(*actual));
        if (actual) {
            size_t k=0;
            actual[k++]=ip.data;
            if (arg.len) actual[k++]=arg.data;
            actual[k++]=exe.data;
            for (size_t i=1;i<n;++i) actual[k++]=a[i];
            BwSpawnOpts o={ip.data,actual,m,t->cwd,env.items,env.n,empty?empty:t->in,t->out,t->err,NULL,false};
            BwProc *p=bw_pal_spawn(&o,&err);
            if (p) {
                if (!bw_pal_wait(p,NULL,&rc,&err)) { rc=126; diagnostic(t,a[0],"cannot wait for process",err); }
                else rc=rc==255?124:rc?123:0;
                bw_pal_proc_destroy(p);
            }
            else { rc=err==E2BIG?-2:err==ENOENT?127:126; if (rc!=-2) diagnostic(t,a[0],"cannot execute",err); }
        } else diagnostic(t,a[0],"memory exhausted",ENOMEM);
        bw_sb_destroy(&ip); bw_sb_destroy(&ii); bw_sb_destroy(&ia); goto done;
    }
#endif
    {
        BwSpawnOpts o={exe.data,(const char *const *)a,n,t->cwd,env.items,env.n,empty?empty:t->in,t->out,t->err,NULL,kind==BW_EXE_BATCH};
        BwProc *p=bw_pal_spawn(&o,&err);
        if (!p) { rc=err==E2BIG?-2:err==ENOENT?127:126; if (rc!=-2) diagnostic(t,a[0],"cannot execute",err); }
        else {
            if (!bw_pal_wait(p,NULL,&rc,&err)) { rc=126; diagnostic(t,a[0],"cannot wait for process",err); }
            else rc=rc==255?124:rc?123:0;
            bw_pal_proc_destroy(p);
        }
    }
done:
    free(actual); bw_fd_release(empty);
    bw_sb_destroy(&exe); bw_sb_destroy(&interp); bw_sb_destroy(&arg); env_destroy(&env);
    return rc;
}
static int execute_batch(Tool *t, char **a, size_t fixed, size_t count, bool echo_fallback, bool empty_stdin)
{
    int rc=execute(t,a,fixed+count,echo_fallback,empty_stdin);
    if (rc!=-2) return rc;
    if (count<=1) { diagnostic(t,a[0],"single argument exceeds command size limit",E2BIG); return 126; }
    size_t half=count/2;
    rc=execute_batch(t,a,fixed,half,echo_fallback,empty_stdin);
    if (rc==124 || rc==126 || rc==127) return rc;
    memmove(a+fixed,a+fixed+half,(count-half)*sizeof(*a));
    int rest=execute_batch(t,a,fixed,count-half,echo_fallback,empty_stdin);
    return rest?rest:rc;
}
static bool replace_all(BwStrBuf *b,const char *s,const char *needle,const char *value,size_t budget)
{
    size_t n=strlen(needle);
    while (*s) {
        const char *p=strstr(s,needle);
        if (!p) return strlen(s)<=budget-b->len && bw_sb_append_cstr(b,s);
        if ((size_t)(p-s)>budget-b->len || strlen(value)>budget-b->len-(size_t)(p-s) ||
            !bw_sb_append(b,s,(size_t)(p-s)) || !bw_sb_append_cstr(b,value)) return false;
        s=p+n;
    }
    return bw_sb_reserve(b,0);
}

typedef enum { FN_TRUE,FN_AND,FN_OR,FN_NOT,FN_NAME,FN_INAME,FN_PATH,FN_TYPE,FN_SIZE,
    FN_EMPTY,FN_PRUNE,FN_PRINT,FN_PRINT0,FN_EXEC,FN_BATCH } FindKind;
typedef struct FindNode {
    FindKind kind;
    struct FindNode *a,*b;
    const char *value;
    uint64_t size,unit;
    char sign;
    char **cmd;
    size_t nc;
    BwStrList pending;
    size_t cost;
} FindNode;
typedef struct {
    Tool *t;
    char **argv;
    int argc,pos;
    size_t min,max,nodes;
    bool action, bad;
} FindParser;
static FindNode *new_node(FindParser *p,FindKind kind)
{
    if (++p->nodes>512) { p->bad=true; return NULL; }
    FindNode *n=calloc(1,sizeof(*n));
    if (!n) p->bad=true;
    else n->kind=kind;
    return n;
}
static void free_node(FindNode *n)
{
    if (!n) return;
    free_node(n->a); free_node(n->b); bw_strlist_destroy(&n->pending); free(n);
}
static const char *peek_find(FindParser *p) { return p->pos<p->argc?p->argv[p->pos]:""; }
static bool eat_find(FindParser *p,const char *s)
{
    if (p->pos<p->argc && !strcmp(peek_find(p),s)) { ++p->pos; return true; }
    return false;
}
static FindNode *parse_or(FindParser *p,unsigned depth);
static FindNode *parse_atom(FindParser *p,unsigned depth)
{
    if (depth>128 || p->pos==p->argc) { p->bad=true; return NULL; }
    if (eat_find(p,"!") || eat_find(p,"-not")) {
        FindNode *n=new_node(p,FN_NOT);
        if (n) n->a=parse_atom(p,depth+1);
        return n;
    }
    if (eat_find(p,"(")) {
        FindNode *n=parse_or(p,depth+1);
        if (!eat_find(p,")")) p->bad=true;
        return n;
    }
    const char *s=p->argv[p->pos++];
    FindKind kind;
    if (!strcmp(s,"-name")) kind=FN_NAME;
    else if (!strcmp(s,"-iname")) kind=FN_INAME;
    else if (!strcmp(s,"-path")) kind=FN_PATH;
    else if (!strcmp(s,"-type")) kind=FN_TYPE;
    else if (!strcmp(s,"-size")) kind=FN_SIZE;
    else if (!strcmp(s,"-empty")) kind=FN_EMPTY;
    else if (!strcmp(s,"-prune")) kind=FN_PRUNE;
    else if (!strcmp(s,"-print")) kind=FN_PRINT;
    else if (!strcmp(s,"-print0")) kind=FN_PRINT0;
    else if (!strcmp(s,"-exec")) kind=FN_EXEC;
    else if (!strcmp(s,"-mindepth") || !strcmp(s,"-maxdepth")) {
        size_t num;
        if (p->pos==p->argc || !number(p->argv[p->pos++],&num)) { p->bad=true; return NULL; }
        if (s[2]=='i') p->min=num; else p->max=num;
        return new_node(p,FN_TRUE);
    } else { p->bad=true; return NULL; }
    FindNode *n=new_node(p,kind);
    if (!n) return NULL;
    if (kind>=FN_NAME && kind<=FN_SIZE) {
        if (p->pos==p->argc) { p->bad=true; return n; }
        n->value=p->argv[p->pos++];
        if (kind==FN_TYPE && (strlen(n->value)!=1 || !strchr("fdl",*n->value))) p->bad=true;
        if (kind==FN_SIZE) {
            const char *q=n->value;
            if (*q=='+'||*q=='-') n->sign=*q++;
            if (!isdigit((unsigned char)*q)) p->bad=true;
            while (isdigit((unsigned char)*q)) {
                unsigned d=(unsigned)(*q++-'0');
                if (n->size>(UINT64_MAX-d)/10) { p->bad=true; break; }
                n->size=n->size*10+d;
            }
            n->unit=512;
            if (*q) {
                switch (*q++) {
                    case 'c': n->unit=1; break; case 'b': n->unit=512; break;
                    case 'w': n->unit=2; break; case 'k': n->unit=1024; break;
                    case 'M': n->unit=1024*1024; break; case 'G': n->unit=1024*1024*1024; break;
                    default: p->bad=true;
                }
                if (*q) p->bad=true;
            }
        }
    } else if (kind==FN_EXEC) {
        p->action=true;
        int start=p->pos;
        while (p->pos<p->argc && strcmp(peek_find(p),";") &&
               (strcmp(peek_find(p),"+") || p->pos==start || strcmp(p->argv[p->pos-1],"{}"))) ++p->pos;
        if (p->pos==p->argc || p->pos==start) { p->bad=true; return n; }
        n->cmd=p->argv+start; n->nc=(size_t)(p->pos-start);
        if (eat_find(p,"+")) {
            n->kind=FN_BATCH;
            if (n->nc<2 || strcmp(n->cmd[n->nc-1],"{}")) p->bad=true;
            else {
                --n->nc;
                for (size_t i=0;i<n->nc;++i) if (strstr(n->cmd[i],"{}")) p->bad=true;
            }
            n->cost=args_cost(n->cmd,n->nc);
            if (n->cost>=ARG_LIMIT) p->bad=true;
        } else ++p->pos;
    } else if (kind==FN_PRINT || kind==FN_PRINT0) p->action=true;
    return n;
}
static FindNode *combine(FindParser *p,FindKind kind,FindNode *a,FindNode *b)
{
    FindNode *n=new_node(p,kind);
    if (!n) { free_node(a); free_node(b); return NULL; }
    n->a=a; n->b=b; return n;
}
static FindNode *parse_and(FindParser *p,unsigned depth)
{
    FindNode *n=parse_atom(p,depth);
    while (!p->bad && p->pos<p->argc) {
        const char *s=peek_find(p);
        if (!strcmp(s,")") || !strcmp(s,"-o") || !strcmp(s,"-or")) break;
        if (eat_find(p,"-a") || eat_find(p,"-and")) {}
        n=combine(p,FN_AND,n,parse_atom(p,depth));
    }
    return n;
}
static FindNode *parse_or(FindParser *p,unsigned depth)
{
    FindNode *n=parse_and(p,depth);
    while (!p->bad && (eat_find(p,"-o") || eat_find(p,"-or")))
        n=combine(p,FN_OR,n,parse_and(p,depth));
    return n;
}
static bool batch_flush(Tool *t,FindNode *n)
{
    if (!n->pending.count) return true;
    size_t cnt=n->nc+n->pending.count;
    char **a=malloc(cnt*sizeof(*a));
    bool ok=false;
    if (a) {
        memcpy(a,n->cmd,n->nc*sizeof(*a));
        memcpy(a+n->nc,n->pending.items,n->pending.count*sizeof(*a));
        ok=execute_batch(t,a,n->nc,n->pending.count,false,false)==0; free(a);
    }
    if (!ok) diagnostic(t,NULL,"batched command failed",0);
    bw_strlist_destroy(&n->pending); n->cost=args_cost(n->cmd,n->nc);
    return ok;
}
static void flush_tree(Tool *t,FindNode *n)
{
    if (!n) return;
    flush_tree(t,n->a); flush_tree(t,n->b);
    if (n->kind==FN_BATCH) (void)batch_flush(t,n);
}
static bool any_entry(const char *name,bool dir,void *ud)
{
    (void)dir;
    if (!strcmp(name,".") || !strcmp(name,"..")) return true;
    *(bool *)ud=true; return false;
}
static bool eval_find(Tool *t,FindNode *n,const char *path,const char *base,const BwStat *st,bool *prune)
{
    switch (n->kind) {
        case FN_TRUE: return true;
        case FN_AND: return eval_find(t,n->a,path,base,st,prune) && eval_find(t,n->b,path,base,st,prune);
        case FN_OR: return eval_find(t,n->a,path,base,st,prune) || eval_find(t,n->b,path,base,st,prune);
        case FN_NOT: return !eval_find(t,n->a,path,base,st,prune);
        case FN_NAME: case FN_INAME: case FN_PATH: {
            const char *s=n->kind==FN_PATH?path:base;
            return bw_pattern_match(n->value,strlen(n->value),s,strlen(s),n->kind==FN_INAME);
        }
        case FN_TYPE: return *n->value=='l'?st->is_symlink:!st->is_symlink && (*n->value=='f'?st->is_regular:st->is_dir);
        case FN_SIZE: {
            uint64_t size=st->size/n->unit+(st->size%n->unit!=0);
            return n->sign=='+'?size>n->size:n->sign=='-'?size<n->size:size==n->size;
        }
        case FN_EMPTY:
            if (st->is_symlink) return false;
            if (st->is_dir) {
                bool any=false;
                if (!bw_pal_readdir(t->cwd,path,any_entry,&any)) { diagnostic(t,path,"cannot read directory",0); return false; }
                return !any;
            }
            return st->is_regular && !st->size;
        case FN_PRUNE: *prune=true; return true;
        case FN_PRINT: case FN_PRINT0:
            return say(t,path) && emit(t,n->kind==FN_PRINT?"\n":"",1);
        case FN_EXEC: {
            BwStrList a={0}; bool ok=true;
            for (size_t i=0;i<n->nc && ok && args_cost(a.items,a.count)<=ARG_LIMIT;++i) {
                BwStrBuf b={0};
                ok=replace_all(&b,n->cmd[i],"{}",path,ARG_LIMIT-args_cost(a.items,a.count)) && bw_strlist_push(&a,b.data,b.len);
                bw_sb_destroy(&b);
            }
            if (!ok || args_cost(a.items,a.count)>ARG_LIMIT) { diagnostic(t,path,"command arguments exceed memory limit",0); ok=false; }
            else {
                int rc=execute(t,a.items,a.count,false,false);
                if (rc==-2) diagnostic(t,path,"argument list too long",E2BIG);
                ok=rc==0;
            }
            bw_strlist_destroy(&a); return ok;
        }
        case FN_BATCH: {
            size_t cost=arg_cost(path);
            if (cost>ARG_LIMIT-args_cost(n->cmd,n->nc)) { diagnostic(t,path,"argument list too long",0); return false; }
            if (cost>ARG_LIMIT-n->cost) (void)batch_flush(t,n);
            if (!bw_strlist_push(&n->pending,path,strlen(path))) { diagnostic(t,path,"memory exhausted",ENOMEM); return false; }
            n->cost+=cost; return true;
        }
    }
    return false;
}
static void walk_find(Tool *t,FindParser *p,FindNode *n,const char *path,size_t depth)
{
    BwStat st;
    if (!bw_pal_stat(t->cwd,path,false,&st)) { diagnostic(t,path,"cannot access file",0); return; }
    const char *base=path;
    for (const char *s=path;*s;++s) if (separator(*s) && s[1]) base=s+1;
    BwStrBuf b={0};
    size_t len=strlen(base);
    while (len>1 && separator(base[len-1])) --len;
    if (!bw_sb_append(&b,base,len)) { diagnostic(t,path,"memory exhausted",ENOMEM); return; }
    bool prune=false;
    if (depth>=p->min && eval_find(t,n,path,b.data,&st,&prune) && !p->action) {
        say(t,path); say(t,"\n");
    }
    bw_sb_destroy(&b);
    if (prune || !st.is_dir || st.is_symlink || depth>=p->max || t->output_failed) return;
    if (depth>=64) { diagnostic(t,path,"recursion depth exceeded",0); return; }
    Directory d={0};
    if (directory(t,path,&d)) for (size_t i=0;i<d.names.count && !t->output_failed;++i) {
        BwStrBuf child={0};
        if (!join_walk_path(&child,path,d.names.items[i])) diagnostic(t,path,"memory exhausted",ENOMEM);
        else walk_find(t,p,n,child.data,depth+1);
        bw_sb_destroy(&child);
    }
    bw_strlist_destroy(&d.names);
}
int tool_find(Tool *t,int argc,char **argv)
{
    if (argc && !strcmp(argv[0], "--help")) return tool_help(t, "Usage: find [PATH]... [EXPRESSION]\n  -name PATTERN; -type f/d; -maxdepth N; -print/-print0; -exec COMMAND ;\n  --help  display this help and exit\n");
    int start=0;
    if (argc && !strcmp(argv[0],"--")) { ++argv; --argc; }
    while (start<argc && argv[start][0]!='-' && strcmp(argv[start],"!") && strcmp(argv[start],"(") && strcmp(argv[start],")")) ++start;
    FindParser p={.t=t,.argv=argv,.argc=argc,.pos=start,.max=SIZE_MAX};
    FindNode *n=start==argc?new_node(&p,FN_TRUE):parse_or(&p,0);
    if (p.bad || !n || p.pos!=argc) diagnostic(t,NULL,"unknown predicate or incomplete expression",0);
    else {
        if (!start) walk_find(t,&p,n,".",0);
        else for (int i=0;i<start;++i) walk_find(t,&p,n,argv[i],0);
        flush_tree(t,n);
    }
    free_node(n); return t->failed?1:0;
}

/* 容量增长、每项分配开销及执行工作区统一纳入内存预算。 */
bool bwtools_xargs_token_budget(size_t count, size_t capacity, size_t bytes, size_t len)
{
    const size_t budget=DATA_LIMIT-ARG_LIMIT*(sizeof(char *)+2u);
    if (count>capacity || capacity>budget/sizeof(char *) ||
        count>=budget/(sizeof(char *)+16u)) return false;
    if (count==capacity) capacity=capacity?capacity*2:8;
    if (capacity>budget/sizeof(char *) || bytes>budget-capacity*sizeof(char *)) return false;
    size_t remaining=budget-capacity*sizeof(char *)-bytes;
    return remaining>=17 && len<=remaining-17;
}
static bool add_token(BwStrList *tokens,BwStrBuf *b,size_t *bytes)
{
    if (!bwtools_xargs_token_budget(tokens->count,tokens->cap,*bytes,b->len)) return false;
    *bytes+=b->len+17;
    bool ok=bw_strlist_push(tokens,b->data?b->data:"",b->len);
    bw_sb_clear(b); return ok;
}
int tool_xargs(Tool *t,int argc,char **argv)
{
    int i=0, delimiter=-1, result=0;
    size_t max=SIZE_MAX, limit=ARG_LIMIT;
    bool noempty=false;
    const char *repl=NULL;
    for (;i<argc;++i) {
        const char *a=argv[i];
        if (!strcmp(a, "--help")) { return tool_help(t, "Usage: xargs [OPTION]... [COMMAND [ARG]...]\n  -0 NUL input; -d DELIM separator; -r skip empty input; -n N max arguments; -I REPL replace; -s N size limit\n  --help  display this help and exit\n"); }
        if (!strcmp(a,"--")) { ++i; break; }
        if (a[0]!='-' || !a[1]) break;
        if (!strcmp(a,"--no-run-if-empty")) { noempty=true; continue; }
        for (size_t k=1;a[k];++k) {
            char c=a[k];
            if (c=='0') delimiter=0;
            else if (c=='r') noempty=true;
            else if (strchr("dnIs",c)) {
                const char *v=a[k+1]?a+k+1:(++i<argc?argv[i]:NULL);
                size_t z;
                if (!v) goto syntax;
                if (c=='d') {
                    if (strlen(v)==1) delimiter=(unsigned char)*v;
                    else if (!strcmp(v,"\\n")) delimiter='\n';
                    else if (!strcmp(v,"\\t")) delimiter='\t';
                    else if (!strcmp(v,"\\0")) delimiter=0;
                    else goto syntax;
                } else if (c=='I') { if (!*v) goto syntax; repl=v; }
                else { if (!number(v,&z) || !z) goto syntax; if (c=='n') max=z; else { if (z>ARG_LIMIT) goto syntax; limit=z; } }
                k=strlen(a)-1;
            } else goto syntax;
        }
    }
    if (repl && delimiter<0) delimiter='\n';
    char *fallback[]={"echo"};
    char **cmd=i==argc?fallback:argv+i;
    size_t nc=i==argc?1:(size_t)(argc-i), base=args_cost(cmd,nc);
    if (base>limit) goto syntax;
    BwStrList tokens={0}; BwStrBuf token={0};
    unsigned char buf[8192]; char quote=0;
    bool escape=false, active=false;
    size_t total=0, token_bytes=0;
    ptrdiff_t count;
    while ((count=read_input(t,t->in,"-",buf,sizeof(buf)))>0) {
        if ((size_t)count>DATA_LIMIT-total) goto input_error;
        total+=(size_t)count;
        for (ptrdiff_t k=0;k<count;++k) {
            unsigned char c=buf[k];
            if (delimiter>=0) {
                if (c==delimiter) { if (!add_token(&tokens,&token,&token_bytes)) goto input_error; active=false; continue; }
            } else {
                if (escape) escape=false;
                else if (quote) { if (c==(unsigned char)quote) { quote=0; continue; } }
                else if (c=='\\') { escape=true; active=true; continue; }
                else if (c=='\'' || c=='"') { quote=(char)c; active=true; continue; }
                else if (isspace(c)) { if (active && !add_token(&tokens,&token,&token_bytes)) goto input_error; active=false; continue; }
            }
            if (!c || token.len>=ARG_LIMIT || !bw_sb_push_char(&token,(char)c)) goto input_error;
            active=true;
        }
    }
    if (count<0 || quote || escape) goto input_error;
    if (active && !add_token(&tokens,&token,&token_bytes)) goto input_error;
    if (!tokens.count && noempty) goto done_x;
    if (repl) {
        for (size_t k=0;k<tokens.count;++k) {
            BwStrList a={0}; bool ok=true;
            for (size_t j=0;j<nc && ok && args_cost(a.items,a.count)<=limit;++j) {
                BwStrBuf b={0};
                ok=replace_all(&b,cmd[j],repl,tokens.items[k],limit-args_cost(a.items,a.count)) && bw_strlist_push(&a,b.data,b.len);
                bw_sb_destroy(&b);
            }
            int rc=1;
            if (!ok || args_cost(a.items,a.count)>limit) diagnostic(t,NULL,"substituted arguments exceed memory limit",0);
            else { rc=execute(t,a.items,a.count,i==argc,true); if (rc==-2) { diagnostic(t,NULL,"argument list too long",E2BIG); rc=126; } }
            bw_strlist_destroy(&a);
            if (rc==124 || rc==126 || rc==127) { result=rc; break; }
            if (rc) result=123;
        }
    } else {
        size_t k=0;
        do {
            size_t end=k,cost=base;
            while (end<tokens.count && end-k<max) {
                size_t c=arg_cost(tokens.items[end]);
                if (c>limit-cost) break;
                cost+=c; ++end;
            }
            if (end==k && k<tokens.count) { diagnostic(t,NULL,"argument too long",0); result=1; break; }
            size_t n=nc+end-k;
            char **a=malloc(n*sizeof(*a));
            if (!a) { diagnostic(t,NULL,"memory exhausted",ENOMEM); result=1; break; }
            memcpy(a,cmd,nc*sizeof(*a));
            if (end>k) memcpy(a+nc,tokens.items+k,(end-k)*sizeof(*a));
            int rc=execute_batch(t,a,nc,end-k,i==argc,true); free(a);
            if (rc==124 || rc==126 || rc==127) { result=rc; break; }
            if (rc) result=123;
            k=end;
        } while (k<tokens.count);
    }
    goto done_x;
input_error: diagnostic(t,NULL,"invalid input or input exceeds memory limit",0); result=1;
done_x: bw_sb_destroy(&token); bw_strlist_destroy(&tokens); return result;
syntax: diagnostic(t,NULL,"invalid option or argument",0); return 1;
}
