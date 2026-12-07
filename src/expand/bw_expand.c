#include "expand/bw_expand.h"
#include "frontend/bw_lexer.h"
#include "base/bw_utf8.h"
#include "pal/bw_pal.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <limits.h>

typedef struct {
    BwStrBuf text,flags;
    bool keep;
} Field;
typedef struct {
    Field *v;
    size_t n,cap;
} Fields;
typedef struct {
    const BwExpandHooks *h;
    BwExpandStatus err;
    char *msg;
    size_t cap;
    unsigned depth;
} Expand;
enum { SPLIT=1, QUOTED=2, EMPTY_MARK=4 };
static const char *str(const BwStrBuf *b) { return b->data?b->data:""; }
static void error(Expand *e,BwExpandStatus s,const char *m) {
    if(e->err) return;
    e->err=s;
    if(e->msg&&e->cap) (void)snprintf(e->msg,e->cap,"%s",m);
}
static void unbound(Expand *e,const char *name,size_t len,const char *sub,const char *message) {
    if(e->err) return;
    if(e->msg&&e->cap) {
        int n=len>INT_MAX?INT_MAX:(int)len;
        if(sub) snprintf(e->msg,e->cap,"%.*s[%s]: %s",n,name,sub,message);
        else snprintf(e->msg,e->cap,"%.*s: %s",n,name,message);
    }
    e->err=BW_EXP_ERR_UNBOUND;
}
static void oom(Expand *e) { error(e,BW_EXP_ERR_OOM,"memory exhausted during expansion"); }
static bool checked(Expand *e,bool ok) { if(!ok) oom(e); return ok; }
static void fields_free(Fields *f) {
    for(size_t i=0;i<f->n;++i) { bw_sb_destroy(&f->v[i].text); bw_sb_destroy(&f->v[i].flags); }
    free(f->v); memset(f,0,sizeof *f);
}
static bool field_new(Expand *e,Fields *f) {
    if(f->n==f->cap) {
        if(f->cap>SIZE_MAX/2/sizeof(Field)) { oom(e); return false; }
        size_t cap=f->cap?f->cap*2:4;
        Field *p=realloc(f->v,cap*sizeof *p); if(!checked(e,p!=NULL)) return false;
        f->v=p; f->cap=cap;
    }
    f->v[f->n++]=(Field){0}; return true;
}
static void append(Expand *e,Fields *f,const char *s,size_t n,unsigned flag,bool keep) {
    if(e->err||(!f->n&&!field_new(e,f))) return;
    Field *a=&f->v[f->n-1]; a->keep|=keep;
    if(!n&&keep) { s=""; n=1; flag=QUOTED|EMPTY_MARK; }
    if(!checked(e,bw_sb_append(&a->text,s,n))||!checked(e,bw_sb_reserve(&a->flags,n))) return;
    if(n) memset(a->flags.data+a->flags.len,(int)flag,n);
    a->flags.len+=n;
    if(a->flags.data) a->flags.data[a->flags.len]=0;
}
static bool get(Expand *e,const char *name,const char *sub,BwStrBuf *v,bool *set) {
    *set=false;
    if(!sub&&strlen(name)==1&&strchr("?$!#0-",name[0])&&e->h->get_special) {
        *set=e->h->get_special(name,v,e->h->userdata); return true;
    }
    if(!sub&&!strcmp(name,"BASH_SUBSHELL")&&e->h->get_special) {
        *set=e->h->get_special(name,v,e->h->userdata); return true;
    }
    if(e->h->get_var&&!e->h->get_var(name,strlen(name),sub,v,set,e->h->userdata)) {
        error(e,BW_EXP_ERR_BAD_SUB,"cannot read variable"); return false;
    }
    return true;
}
static void ifs_get(Expand *e,BwStrBuf *b) {
    bool set; if(get(e,"IFS",NULL,b,&set)&&!set) checked(e,bw_sb_append_cstr(b," \t\n"));
}
static void ifs_join(Expand *e,const BwStrBuf *ifs,BwStrBuf *out) {
    if(ifs->len) {
        uint32_t cp; size_t n=bw_utf8_decode(ifs->data,ifs->len,&cp);
        checked(e,bw_sb_append(out,ifs->data,n));
    }
}
static bool ar_get(const char *s,size_t n,const char *sub,BwStrBuf *b,void *ud) {
    Expand *e=ud; bool set=false;
    bool ok=e->h->get_var&&e->h->get_var(s,n,sub,b,&set,e->h->userdata);
    if(ok&&!set&&e->h->nounset) unbound(e,s,n,sub,"unbound variable");
    return ok&&set;
}
static bool ar_set(const char *s,size_t n,const char *sub,int64_t value,void *ud) {
    Expand *e=ud; char buf[32]; int k=snprintf(buf,sizeof buf,"%lld",(long long)value);
    return k>=0&&e->h->set_var&&e->h->set_var(s,n,sub,buf,(size_t)k,e->h->userdata);
}
static bool ar_is_assoc(const char *s,size_t n,void *ud) {
    Expand *e=ud;
    return e->h->is_assoc_array&&e->h->is_assoc_array(s,n,e->h->userdata);
}
static void scalar(Expand *,const BwWord *,BwStrBuf *,bool,bool);
static bool arithmetic_span(Expand *e, const char *s, size_t n, bool heredoc, BwStrBuf *out)
{
    BwArena arena;
    bw_arena_init(&arena, 4096);
    BwParseResult result = {0};
    BwLex lex = {.arena=&arena, .result=&result, .opts={.max_depth=64}};
    BwWord *w = bw_lex_span(&lex, s, n, heredoc);
    if (result.status != BW_PARSE_OK) error(e, BW_EXP_ERR_ARITH, result.err_msg);
    else scalar(e, w, out, false, false);
    bw_arena_destroy(&arena);
    return !e->err;
}

static bool ar_expand_sub(const char *s, size_t n, BwStrBuf *out, void *ud)
{
    return arithmetic_span(ud, s, n, false, out);
}

static int64_t arithmetic(Expand *e,const char *s,size_t n) {
    int64_t v=0; char msg[128];
    BwArithHooks h={ar_get,ar_set,ar_is_assoc,e,e->h->nounset,ar_expand_sub};
    BwStrBuf expanded={0};
    /* 关联数组的下标保留原始引号及参数，交给算术求值器按需展开。 */
    size_t start = 0;
    for (size_t i = 0; i < n && !e->err;) {
        if (s[i] == '\\' && i + 1 < n) { i += 2; continue; }
        if (s[i] == '\'' || s[i] == '"' || s[i] == '`') {
            char quote = s[i++];
            while (i < n && s[i] != quote) {
                if (s[i] == '\\' && quote != '\'' && i + 1 < n) ++i;
                ++i;
            }
            if (i < n) ++i;
            continue;
        }
        if (s[i] == '$' && i + 1 < n && (s[i+1] == '{' || s[i+1] == '(')) {
            char open = s[i+1], close = open == '{' ? '}' : ')';
            size_t depth = 1;
            i += 2;
            char quote = 0;
            while (i < n && depth) {
                char ch = s[i++];
                if (ch == '\\' && quote != '\'' && i < n) { ++i; continue; }
                if (quote) {
                    if (ch == quote) quote = 0;
                } else if (ch == '\'' || ch == '"' || ch == '`') quote = ch;
                else if (ch == open) ++depth;
                else if (ch == close) --depth;
            }
            continue;
        }
        if (!isalpha((unsigned char)s[i]) && s[i] != '_') { ++i; continue; }
        size_t name = i++;
        while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_')) ++i;
        size_t bracket = i;
        while (bracket < n && isspace((unsigned char)s[bracket])) ++bracket;
        if ((name && (s[name-1] == '$' || isalnum((unsigned char)s[name-1]))) ||
            bracket == n || s[bracket] != '[' || !ar_is_assoc(s + name, i - name, e)) continue;
        size_t end = bracket + 1 + bw_arith_subscript_end(s + bracket + 1, n - bracket - 1);
        if (end == n) break;
        arithmetic_span(e, s + start, bracket + 1 - start, true, &expanded);
        checked(e, bw_sb_append(&expanded, s + bracket + 1, end - bracket));
        start = i = end + 1;
    }
    if (!e->err) arithmetic_span(e, s + start, n - start, true, &expanded);
    if(!e->err&&bw_arith_eval(str(&expanded),expanded.len,&h,&v,msg,sizeof msg)!=BW_ARITH_OK)
        error(e,BW_EXP_ERR_ARITH,msg);
    bw_sb_destroy(&expanded);
    return v;
}
BwExpandStatus bw_expand_arithmetic(BwSlice expr,const BwExpandHooks *hooks,int64_t *out,char *err,size_t cap) {
    Expand e={hooks,BW_EXP_OK,err,cap,0};
    *out=arithmetic(&e,expr.data,expr.len);
    return e.err;
}
static void word(Expand *,const BwWord *,Fields *,bool,bool);
static void join_fields(Expand *e,Fields *f,BwStrBuf *out,bool pattern) {
    BwStrBuf ifs={0}; if(f->n>1) ifs_get(e,&ifs);
    for(size_t i=0;i<f->n&&!e->err;++i) {
        Field *a=&f->v[i];
        if(i) ifs_join(e,&ifs,out);
        for(size_t j=0;j<a->text.len&&!e->err;++j) {
            if(a->flags.data[j]&EMPTY_MARK) continue;
            char c=a->text.data[j];
            if(pattern&&(a->flags.data[j]&QUOTED)&&strchr("*?[]\\",c)) checked(e,bw_sb_push_char(out,'\\'));
            checked(e,bw_sb_push_char(out,c));
        }
    }
    bw_sb_destroy(&ifs);
}
static void scalar(Expand *e,const BwWord *w,BwStrBuf *out,bool tilde,bool pattern) {
    Fields f={0}; word(e,w,&f,false,tilde); join_fields(e,&f,out,pattern); fields_free(&f);
}
static void replacement(Expand *e,const BwWord *w,BwStrBuf *out) {
    Fields f={0}; word(e,w,&f,false,false);
    BwStrBuf ifs={0}; if(f.n>1) ifs_get(e,&ifs);
    for(size_t i=0;i<f.n&&!e->err;++i) {
        if(i) ifs_join(e,&ifs,out);
        Field *a=&f.v[i];
        for(size_t j=0;j<a->text.len&&!e->err;++j) {
            if(a->flags.data[j]&EMPTY_MARK) continue;
            char c=a->text.data[j];
            if((a->flags.data[j]&QUOTED)&&(c=='&'||c=='\\')) checked(e,bw_sb_push_char(out,'\\'));
            checked(e,bw_sb_push_char(out,c));
        }
    }
    bw_sb_destroy(&ifs); fields_free(&f);
}
static bool is_all(const char *s) { return s&&s[0]&&(s[0]=='@'||s[0]=='*')&&!s[1]; }
static size_t unicode_len(const char *s,size_t n) {
    size_t count=0;
    for(size_t i=0;i<n;++count) { uint32_t cp; i+=bw_utf8_decode(s+i,n-i,&cp); }
    return count;
}
static size_t unicode_offset(const char *s,size_t n,size_t count) {
    size_t i=0;
    while(i<n&&count--) { uint32_t cp; i+=bw_utf8_decode(s+i,n-i,&cp); }
    return i;
}
static void emit_array(Expand *e,Fields *f,const BwStrList *list,size_t start,size_t end,bool at,bool q) {
    unsigned flag=q?QUOTED:SPLIT;
    if(at||!q) {
        for(size_t i=start;i<end&&!e->err;++i) {
            if(i>start&&!field_new(e,f)) break;
            append(e,f,list->items[i],strlen(list->items[i]),flag,q);
        }
    } else {
        BwStrBuf b={0},ifs={0}; ifs_get(e,&ifs);
        for(size_t i=start;i<end&&!e->err;++i) {
            if(i>start) ifs_join(e,&ifs,&b);
            checked(e,bw_sb_append_cstr(&b,list->items[i]));
        }
        append(e,f,str(&b),b.len,flag,q);
        bw_sb_destroy(&b); bw_sb_destroy(&ifs);
    }
}
static void pattern_op(Expand *e,BwParamOp op,const char *s,size_t n,const BwStrBuf *arg,const BwStrBuf *rep,BwStrBuf *out) {
    if(op<=BW_PARAM_TRIM_LEFT_LONG)
        checked(e,bw_pattern_trim_left(s,n,str(arg),arg->len,op==BW_PARAM_TRIM_LEFT_LONG,out));
    else if(op<=BW_PARAM_TRIM_RIGHT_LONG)
        checked(e,bw_pattern_trim_right(s,n,str(arg),arg->len,op==BW_PARAM_TRIM_RIGHT_LONG,out));
    else if(op<=BW_PARAM_SUB_SUFFIX)
        checked(e,bw_pattern_subst(s,n,str(arg),arg->len,str(rep),rep->len,op-BW_PARAM_SUB_ONE,out));
    else {
        bool upper=op<=BW_PARAM_UPPER_ALL,every=op==BW_PARAM_UPPER_ALL||op==BW_PARAM_LOWER_ALL;
        for(size_t i=0;i<n;) {
            uint32_t cp; size_t k=bw_utf8_decode(s+i,n-i,&cp);
            if(k==1&&(i==0||every)&&(!arg->len||bw_pattern_match(str(arg),arg->len,s+i,k,false))) {
                unsigned char c=(unsigned char)s[i];
                checked(e,bw_sb_push_char(out,(char)(upper?toupper(c):tolower(c))));
            } else checked(e,bw_sb_append(out,s+i,k));
            i+=k;
        }
    }
}
static void param(Expand *e,const BwParam *p,Fields *f,bool q) {
    BwStrBuf sub={0},v={0},arg={0},rep={0},result={0},ind={0};
    BwStrList list={0};
    const char *name=p->name,*idx=NULL;
    bool set=false,all=false;
    unsigned flag=q?QUOTED:SPLIT;
    if(!name) { error(e,BW_EXP_ERR_BAD_SUB,"bad substitution"); goto done; }
    if(p->subscript) { scalar(e,p->subscript,&sub,false,false); idx=str(&sub); }
    bool keys=p->indirect&&is_all(idx);
    if(p->indirect&&!keys) {
        if(!get(e,name,idx,&ind,&set)||!set||!ind.len) { error(e,BW_EXP_ERR_BAD_SUB,"invalid indirect expansion"); goto done; }
        name=str(&ind); idx=NULL;
    }
    all=is_all(idx)||(!idx&&is_all(name));
    if(all) {
        bool (*array)(const char *,size_t,BwStrList *,bool *,void *)=keys?e->h->get_array_keys:e->h->get_array_all;
        if(array&&!array(name,strlen(name),&list,&set,e->h->userdata))
            error(e,BW_EXP_ERR_BAD_SUB,"cannot read array");
        BwStrBuf ifs={0}; ifs_get(e,&ifs);
        for(size_t i=0;i<list.count;++i) {
            if(i) ifs_join(e,&ifs,&v);
            checked(e,bw_sb_append_cstr(&v,list.items[i]));
        }
        bw_sb_destroy(&ifs);
    } else (void)get(e,name,idx,&v,&set);
    if(e->err) goto done;
    if(p->length) {
        if(!set&&e->h->nounset&&!all) { unbound(e,name,strlen(name),idx,"unbound variable"); goto done; }
        size_t n=all?list.count:unicode_len(str(&v),v.len);
        if(e->h->get_var_length) {
            size_t got;
            if(e->h->get_var_length(name,strlen(name),idx,&got,e->h->userdata)) n=got;
        }
        checked(e,bw_sb_appendf(&result,"%zu",n)); goto emit;
    }
    if(p->op>=BW_PARAM_COLON_MINUS&&p->op<=BW_PARAM_PLUS) {
        bool colon=(p->op==BW_PARAM_COLON_MINUS||p->op==BW_PARAM_COLON_ASSIGN||p->op==BW_PARAM_COLON_QMARK||p->op==BW_PARAM_COLON_PLUS);
        bool missing=!set||(colon&&!v.len);
        bool plus=p->op==BW_PARAM_COLON_PLUS||p->op==BW_PARAM_PLUS;
        if(plus?!missing:missing) {
            if(p->op==BW_PARAM_QMARK||p->op==BW_PARAM_COLON_QMARK) {
                scalar(e,p->arg_word,&arg,true,false);
                unbound(e,name,strlen(name),idx,arg.len?str(&arg):
                    colon?"parameter null or not set":"parameter not set");
                goto done;
            }
            if(p->op==BW_PARAM_ASSIGN||p->op==BW_PARAM_COLON_ASSIGN) {
                scalar(e,p->arg_word,&arg,true,false);
                if(!e->err&&(!e->h->set_var||!e->h->set_var(name,strlen(name),idx,str(&arg),arg.len,e->h->userdata)))
                    error(e,BW_EXP_ERR_READONLY,"readonly variable");
                append(e,f,str(&arg),arg.len,flag,q);
            } else {
                Fields nested={0}; word(e,p->arg_word,&nested,q,true);
                for(size_t i=0;i<nested.n&&!e->err;++i) {
                    if(i&&!field_new(e,f)) break;
                    Field *a=&nested.v[i];
                    if(!f->n&&!field_new(e,f)) break;
                    Field *dst=&f->v[f->n-1];
                    checked(e,bw_sb_append(&dst->text,str(&a->text),a->text.len));
                    for(size_t j=0;j<a->flags.len;++j) checked(e,bw_sb_push_char(&dst->flags,(char)(a->flags.data[j]|((a->flags.data[j]&QUOTED)?0:SPLIT))));
                    dst->keep|=a->keep||q;
                }
                if(!nested.n&&q) append(e,f,"",0,flag,true);
                fields_free(&nested);
            }
            goto done;
        }
        if(plus) { append(e,f,"",0,flag,q); goto done; }
    } else if(!set&&e->h->nounset&&!all) { unbound(e,name,strlen(name),idx,"unbound variable"); goto done; }
    bool at=idx?*idx=='@':*name=='@';
    bool transform=(p->op>=BW_PARAM_TRIM_LEFT&&p->op<=BW_PARAM_SUB_SUFFIX)||p->op>=BW_PARAM_UPPER_ONE;
    if(transform) {
        scalar(e,p->arg_word,&arg,false,true);
        if(p->op>=BW_PARAM_SUB_ONE&&p->op<=BW_PARAM_SUB_SUFFIX) replacement(e,p->replacement,&rep);
        if(all) {
            for(size_t i=0;i<list.count&&!e->err;++i) {
                bw_sb_clear(&result);
                pattern_op(e,p->op,list.items[i],strlen(list.items[i]),&arg,&rep,&result);
                checked(e,bw_sb_reserve(&result,0));
                char *item=bw_sb_detach(&result,NULL);
                if(!item) { oom(e); break; }
                free(list.items[i]); list.items[i]=item;
            }
            emit_array(e,f,&list,0,list.count,at,q);
            goto done;
        }
        pattern_op(e,p->op,str(&v),v.len,&arg,&rep,&result);
    } else if(p->op==BW_PARAM_SLICE) {
        scalar(e,p->offset,&arg,false,false);
        int64_t start=arithmetic(e,str(&arg),arg.len);
        scalar(e,p->len,&rep,false,false);
        int64_t len=p->len?arithmetic(e,str(&rep),rep.len):INT64_MAX;
        if(all) {
            bool positional=!idx;
            int64_t n=(int64_t)list.count;
            if(positional) ++n;
            if(start<0) start+=n;
            if(len<0) error(e,BW_EXP_ERR_BAD_SUB,"substring expression < 0");
            if(!e->err&&start>=0&&start<=n) {
                if(len>n-start) len=n-start;
                if(positional&&start==0&&len) {
                    BwStrBuf zero={0};
                    (void)get(e,"0",NULL,&zero,&set);
                    if(checked(e,bw_strlist_push(&list,str(&zero),zero.len))) {
                        char *item=list.items[list.count-1];
                        memmove(list.items+1,list.items,(list.count-1)*sizeof *list.items);
                        list.items[0]=item;
                    }
                    bw_sb_destroy(&zero);
                    if(!e->err) emit_array(e,f,&list,0,(size_t)len,at,q);
                } else {
                    size_t a=(size_t)(start-(positional?1:0));
                    if(!len) a=0;
                    emit_array(e,f,&list,a,a+(size_t)len,at,q);
                }
            }
            goto done;
        }
        int64_t n=(int64_t)unicode_len(str(&v),v.len);
        if(start<0) start+=n;
        if(start>=0&&start<=n) {
            if(len<0) len=n+len-start;
            if(len<0) error(e,BW_EXP_ERR_BAD_SUB,"invalid substring length");
            else {
                if(len>n-start) len=n-start;
                size_t a=unicode_offset(str(&v),v.len,(size_t)start),b=unicode_offset(str(&v),v.len,(size_t)(start+len));
                checked(e,bw_sb_append(&result,str(&v)+a,b-a));
            }
        }
    } else if(all) {
        emit_array(e,f,&list,0,list.count,at,q);
        goto done;
    } else checked(e,bw_sb_append(&result,str(&v),v.len));
emit:
    append(e,f,str(&result),result.len,flag,q);
done:
    bw_sb_destroy(&sub); bw_sb_destroy(&v); bw_sb_destroy(&arg); bw_sb_destroy(&rep);
    bw_sb_destroy(&result); bw_sb_destroy(&ind); bw_strlist_destroy(&list);
}
static void word(Expand *e,const BwWord *w,Fields *f,bool q,bool tilde) {
    if(!w||e->err) return;
    if(++e->depth>128) { error(e,BW_EXP_ERR_BAD_SUB,"expansion nesting too deep"); --e->depth; return; }
    for(size_t i=0;i<w->part_count&&!e->err;++i) {
        const BwWordPart *p=&w->parts[i];
        const char *s=p->text.data?p->text.data:""; size_t n=p->text.len;
        switch(p->kind) {
        case BW_PART_DQUOTE:
            if(!p->quoted||!p->quoted->part_count) append(e,f,"",0,QUOTED,true);
            else word(e,p->quoted,f,true,false);
            break;
        case BW_PART_PARAM: param(e,&p->param,f,q); break;
        case BW_PART_ARITH: {
            int64_t v=arithmetic(e,s,n); char b[32]; int len=snprintf(b,sizeof b,"%lld",(long long)v);
            if(len>=0) append(e,f,b,(size_t)len,q?QUOTED:SPLIT,q);
            break;
        }
        case BW_PART_CMDSUB: {
            BwStrBuf b={0}; int status=0;
            if(!e->h->run_cmdsub||!e->h->run_cmdsub(s,n,&b,&status,e->h->userdata)) error(e,BW_EXP_ERR_CMDSUB,"command substitution failed");
            size_t kept=0;
            for(size_t j=0;j<b.len;++j) if(b.data[j]) b.data[kept++]=b.data[j];
            b.len=kept;
            while(b.len&&b.data[b.len-1]=='\n') --b.len;
            append(e,f,str(&b),b.len,q?QUOTED:SPLIT,q); bw_sb_destroy(&b);
            break;
        }
        case BW_PART_PROCSUB_IN: case BW_PART_PROCSUB_OUT: {
            BwStrBuf b={0};
            if(!e->h->run_procsub || !e->h->run_procsub(p->kind==BW_PART_PROCSUB_IN,s,n,&b,e->h->userdata))
                error(e,BW_EXP_ERR_CMDSUB,"process substitution failed");
            append(e,f,str(&b),b.len,QUOTED,true);
            bw_sb_destroy(&b);
            break;
        }
        case BW_PART_TILDE: {
            BwStrBuf user={0},home={0};
            if(tilde&&n&&checked(e,bw_sb_append(&user,s+1,n-1))&&e->h->get_home&&e->h->get_home(str(&user),&home,e->h->userdata))
                append(e,f,str(&home),home.len,QUOTED,true);
            else append(e,f,s,n,q?QUOTED:0,q);
            bw_sb_destroy(&user); bw_sb_destroy(&home); break;
        }
        case BW_PART_SQUOTE: case BW_PART_DOLLAR_SQUOTE: case BW_PART_ESCAPED:
            append(e,f,s,n,QUOTED,true); break;
        default: append(e,f,s,n,q?QUOTED:0,q); break;
        }
    }
    --e->depth;
}
/* IFS 的非空白字符可以是多字节 UTF-8 字符；只有展开来源允许分词。 */
static size_t sep(const Field *f,size_t i,const BwStrBuf *ifs) {
    if(i>=f->text.len||!(f->flags.data[i]&SPLIT)) return 0;
    uint32_t cp;
    size_t n=bw_utf8_decode(f->text.data+i,f->text.len-i,&cp);
    for(size_t j=0;j<n;++j) if(!(f->flags.data[i+j]&SPLIT)) return 0;
    for(size_t j=0;j<ifs->len;) {
        uint32_t other;
        size_t k=bw_utf8_decode(ifs->data+j,ifs->len-j,&other);
        if(n==k&&!memcmp(f->text.data+i,ifs->data+j,k)) return n;
        j+=k;
    }
    return 0;
}
static bool white(const Field *f,size_t i,const BwStrBuf *ifs) {
    return sep(f,i,ifs)==1&&strchr(" \t\n",f->text.data[i])!=NULL;
}
static void output(Expand *e,const Field *f,size_t a,size_t b,BwStrList *out) {
    BwStrBuf pat={0},plain={0}; bool magic=false;
    for(size_t i=a;i<b&&!e->err;++i) {
        if(f->flags.data[i]&EMPTY_MARK) continue;
        char c=f->text.data[i]; checked(e,bw_sb_push_char(&plain,c)); bool quoted=(f->flags.data[i]&QUOTED)!=0;
        if(!quoted&&(c=='*'||c=='?')) magic=true;
        if(!quoted&&c=='[') {
            for(size_t j=i+1;j<b;++j)
                if(f->text.data[j]==']'&&!(f->flags.data[j]&QUOTED)&&j>i+1) { magic=true; break; }
        }
        if((quoted&&strchr("*?[]\\",c))||(!quoted&&c=='\\')) checked(e,bw_sb_push_char(&pat,'\\'));
        checked(e,bw_sb_push_char(&pat,c));
    }
    if(magic&&!e->h->noglob&&!e->err) {
        size_t before=out->count;
        BwStrBuf here={0};
        const char *cwd=e->h->get_cwd?e->h->get_cwd(e->h->userdata):NULL;
        if(!cwd&&bw_pal_getcwd(&here)) cwd=here.data;
        if(cwd) checked(e,bw_glob_expand(cwd,str(&pat),pat.len,e->h->globstar,e->h->dotglob,e->h->nocaseglob,out));
        bw_sb_destroy(&here);
        if(before!=out->count||e->h->nullglob) { bw_sb_destroy(&pat); bw_sb_destroy(&plain); return; }
    }
    checked(e,bw_strlist_push(out,str(&plain),plain.len)); bw_sb_destroy(&pat); bw_sb_destroy(&plain);
}
static void split(Expand *e,Fields *f,BwStrList *out) {
    BwStrBuf ifs={0}; ifs_get(e,&ifs);
    for(size_t k=0;k<f->n&&!e->err;++k) {
        Field *a=&f->v[k]; size_t n=a->text.len,i=0; bool emitted=false;
        while(white(a,i,&ifs)) ++i;
        while(i<n&&!e->err) {
            size_t start=i;
            while(i<n&&!sep(a,i,&ifs)) ++i;
            size_t end=i;
            bool nonwhite=sep(a,i,&ifs)&&!white(a,i,&ifs);
            while(white(a,i,&ifs)) ++i;
            size_t delim=sep(a,i,&ifs);
            if(delim&&!white(a,i,&ifs)) { nonwhite=true; i+=delim; while(white(a,i,&ifs)) ++i; }
            if(end>start||nonwhite) { output(e,a,start,end,out); emitted=true; }
        }
        if(!emitted&&a->keep) output(e,a,0,0,out);
    }
    bw_sb_destroy(&ifs);
}
/* 花括号预处理只检查未引用的字面部分；其他 AST 节点保留至求值阶段。 */
static bool literal_char(const BwWordPart *p,char c) {
    return p->kind==BW_PART_LITERAL&&p->text.len==1&&p->text.data[0]==c;
}
static void expand_braces(Expand *,BwWordPart *,size_t,BwStrList *,unsigned,size_t *);
static void brace_branch(Expand *e,BwWordPart *p,size_t n,size_t start,size_t end,
                         const BwWordPart *mid,size_t m,BwStrList *out,unsigned depth,size_t *budget) {
    size_t len=start+m+n-end-1;
    BwWordPart *v=malloc((len?len:1)*sizeof *v);
    if(!checked(e,v!=NULL)) return;
    memcpy(v,p,start*sizeof *v);
    if(m) memcpy(v+start,mid,m*sizeof *v);
    memcpy(v+start+m,p+end+1,(n-end-1)*sizeof *v);
    expand_braces(e,v,len,out,depth+1,budget);
    free(v);
}
static bool brace_range(Expand *e,BwWordPart *p,size_t n,size_t a,size_t b,
                        BwStrList *out,unsigned depth,size_t *budget) {
    char buf[128];
    if(b-a-1>=sizeof buf) return false;
    size_t k=0;
    for(size_t i=a+1;i<b;++i) {
        if(p[i].kind!=BW_PART_LITERAL||p[i].text.len!=1) return false;
        buf[k++]=p[i].text.data[0];
    }
    buf[k]=0;
    char *dots=strstr(buf,".."); if(!dots) return false; *dots=0;
    char *right=dots+2,*step=strstr(right,"..");
    if(step) { *step=0; step+=2; }
    char *end1,*end2;
    long long x=strtoll(buf,&end1,10),y=strtoll(right,&end2,10);
    bool alpha=false;
    if(*end1||*end2||end1==buf||end2==right) {
        if(strlen(buf)!=1||strlen(right)!=1||!isalpha((unsigned char)*buf)||!isalpha((unsigned char)*right)) return false;
        x=(unsigned char)*buf; y=(unsigned char)*right; alpha=true;
    }
    long long inc=1;
    if(step) {
        char *end; inc=strtoll(step,&end,10);
        if(end==step||*end||inc==INT64_MIN) return false;
        if(inc<0) inc=-inc;
        if(!inc) inc=1;
    }
    size_t w1=strlen(buf),w2=strlen(right);
    bool pad=!alpha&&((w1>1&&buf[0]=='0')||(w2>1&&right[0]=='0')||
        (w1>2&&buf[0]=='-'&&buf[1]=='0')||(w2>2&&right[0]=='-'&&right[1]=='0'));
    int width=(int)(w1>w2?w1:w2);
    bool asc=x<=y;
    for(;;) {
        char text[128]; int z;
        if(alpha) { text[0]=(char)x; text[1]=0; z=1; }
        else z=snprintf(text,sizeof text,pad?"%0*lld":"%*lld",pad?width:0,x);
        if(z<0||(size_t)z>=sizeof text) { error(e,BW_EXP_ERR_BAD_SUB,"brace range too large"); break; }
        BwWordPart mid[128];
        for(int i=0;i<z;++i) mid[i]=(BwWordPart){.kind=BW_PART_LITERAL,.text={text+i,1}};
        brace_branch(e,p,n,a,b,mid,(size_t)z,out,depth,budget);
        if(e->err||x==y) break;
        if(asc) {
            if((uint64_t)y-(uint64_t)x<(uint64_t)inc) break;
            x+=inc;
        } else {
            if((uint64_t)x-(uint64_t)y<(uint64_t)inc) break;
            x-=inc;
        }
    }
    return true;
}
static void expand_braces(Expand *e,BwWordPart *p,size_t n,BwStrList *out,unsigned depth,size_t *budget) {
    if(e->err) return;
    if(depth>64||!*budget) { error(e,BW_EXP_ERR_BAD_SUB,"brace expansion limit exceeded"); return; }
    --*budget;
    for(size_t a=0;a<n;++a) {
        if(!literal_char(&p[a],'{')) continue;
        size_t level=1,b=a+1; bool comma=false;
        for(;b<n;++b) {
            if(literal_char(&p[b],'{')) ++level;
            else if(literal_char(&p[b],'}')) { if(!--level) break; }
            else if(level==1&&literal_char(&p[b],',')) comma=true;
        }
        if(b==n) continue;
        if(comma) {
            size_t start=a+1; level=0;
            for(size_t i=start;i<=b&&!e->err;++i) {
                if(i==b||(!level&&literal_char(&p[i],','))) {
                    brace_branch(e,p,n,a,b,p+start,i-start,out,depth,budget); start=i+1;
                } else if(literal_char(&p[i],'{')) ++level;
                else if(literal_char(&p[i],'}')) --level;
            }
            return;
        }
        if(brace_range(e,p,n,a,b,out,depth,budget)) return;
    }
    Fields f={0};
    /* 花括号可能产生新的前导 ~，应在参数/命令/算术求值前识别。 */
    size_t first=0;
    if(n&&literal_char(&p[0],'~')) {
        BwStrBuf prefix={0};
        while(first<n&&p[first].kind==BW_PART_LITERAL&&p[first].text.len==1&&
              !strchr("/:",p[first].text.data[0])&&!e->err) {
            checked(e,bw_sb_push_char(&prefix,p[first].text.data[0])); ++first;
        }
        if(first==n||literal_char(&p[first],'/')||literal_char(&p[first],':')) {
            BwWordPart t={.kind=BW_PART_TILDE,.text={str(&prefix),prefix.len}};
            BwWord tw={&t,1,false};
            word(e,&tw,&f,false,true);
        } else first=0;
        bw_sb_destroy(&prefix);
    }
    BwWord w={p+first,n-first,false};
    word(e,&w,&f,false,first==0); split(e,&f,out); fields_free(&f);
}
static void command_word(Expand *e,const BwWord *w,BwStrList *out) {
    if(!w||e->err) return;
    if(!e->h->braceexpand) {
        Fields f={0}; word(e,w,&f,false,true); split(e,&f,out); fields_free(&f); return;
    }
    size_t count=0;
    for(size_t i=0;i<w->part_count;++i) {
        size_t k=w->parts[i].kind==BW_PART_LITERAL&&w->parts[i].text.len?w->parts[i].text.len:1;
        if(k>SIZE_MAX-count) { oom(e); return; }
        count+=k;
    }
    if(count>SIZE_MAX/sizeof(BwWordPart)) { oom(e); return; }
    BwWordPart *p=malloc((count?count:1)*sizeof *p);
    if(!checked(e,p!=NULL)) return;
    size_t k=0;
    for(size_t i=0;i<w->part_count;++i) {
        BwWordPart v=w->parts[i];
        if(v.kind==BW_PART_LITERAL&&v.text.len) {
            size_t len=v.text.len; v.text.len=1;
            for(size_t j=0;j<len;++j) { p[k++]=v; ++v.text.data; }
        } else p[k++]=v;
    }
    size_t budget=10000;
    expand_braces(e,p,count,out,0,&budget); free(p);
}
BwExpandStatus bw_expand_words(BwWord *const *w,size_t n,const BwExpandHooks *h,BwStrList *out,char *err,size_t cap) {
    Expand e={h,BW_EXP_OK,err,cap,0};
    if(err&&cap) *err=0;
    size_t before=out->count;
    for(size_t i=0;i<n&&!e.err;++i) command_word(&e,w[i],out);
    if(e.err) while(out->count>before) free(out->items[--out->count]);
    return e.err;
}
BwExpandStatus bw_expand_single(const BwWord *w,const BwExpandHooks *h,bool tilde,BwStrBuf *out,char *err,size_t cap) {
    Expand e={h,BW_EXP_OK,err,cap,0}; if(err&&cap) *err=0;
    BwStrBuf tmp={0}; scalar(&e,w,&tmp,tilde,false);
    if(!e.err) checked(&e,bw_sb_append(out,str(&tmp),tmp.len));
    bw_sb_destroy(&tmp); return e.err;
}
BwExpandStatus bw_expand_redir(const BwWord *w,const BwExpandHooks *h,BwStrBuf *out,char *err,size_t cap) {
    Expand e={h,BW_EXP_OK,err,cap,0}; if(err&&cap) *err=0;
    BwStrList l={0}; command_word(&e,w,&l);
    if(!e.err) {
        if(l.count!=1) error(&e,BW_EXP_ERR_AMBIGUOUS_REDIR,"ambiguous redirect");
        else checked(&e,bw_sb_append_cstr(out,!strcmp(l.items[0],"/dev/null")?"NUL":l.items[0]));
    }
    bw_strlist_destroy(&l); return e.err;
}
BwExpandStatus bw_expand_heredoc(const BwWord *w,const BwExpandHooks *h,BwStrBuf *out,char *err,size_t cap) {
    return bw_expand_single(w,h,false,out,err,cap);
}
