#include "frontend/bw_lexer.h"
#include "base/bw_utf8.h"
#include <string.h>
#include <stdlib.h>
#include <limits.h>

void bw_lex_fail(BwLex *l, BwParseStatus status, const char *msg) {
    if (l->result->status != BW_PARSE_OK) return;
    l->result->status = status;
    l->result->err_line = 1;
    l->result->err_col = 1;
    for (size_t i = 0; i < l->pos && i < l->len; ++i) {
        if (l->src[i] == '\n') { ++l->result->err_line; l->result->err_col = 1; }
        else ++l->result->err_col;
    }
    size_t n = strlen(msg);
    if (n >= sizeof(l->result->err_msg)) n = sizeof(l->result->err_msg)-1;
    memcpy(l->result->err_msg, msg, n);
    l->result->err_msg[n] = 0;
}
void *bw_lex_alloc(BwLex *l, size_t n, size_t align) {
    void *p = bw_arena_alloc(l->arena, n, align);
    if (!p) bw_lex_fail(l, BW_PARSE_ERROR, "memory exhausted");
    else memset(p, 0, n);
    return p;
}
void *bw_lex_grow(BwLex *l, void *data, size_t n, size_t size, size_t align) {
    if (!n || !(n & (n-1))) {
        size_t cap = n ? n*2 : 1;
        if (cap < n || cap > SIZE_MAX/size) {
            bw_lex_fail(l, BW_PARSE_ERROR, "array too large"); return NULL;
        }
        void *p = bw_lex_alloc(l, cap*size, align);
        if (!p) return NULL;
        if (n) memcpy(p, data, n*size);
        data = p;
    }
    return data;
}
BwSlice bw_lex_slice(BwLex *l, const char *s, size_t n) {
    char *p = bw_arena_strndup(l->arena, s, n);
    if (!p) bw_lex_fail(l, BW_PARSE_ERROR, "memory exhausted");
    return (BwSlice){p,n};
}
bool bw_lex_enter(BwLex *l) {
    if (l->depth >= l->opts.max_depth) {
        bw_lex_fail(l, BW_PARSE_ERROR, "maximum nesting depth exceeded"); return false;
    }
    ++l->depth; return true;
}
bool bw_lex_name_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static bool digit(char c) { return c >= '0' && c <= '9'; }
bool bw_lex_name_char(char c) { return bw_lex_name_start(c) || digit(c); }
static char peek(const BwLex *l, size_t n) {
    return n < l->len-l->pos ? l->src[l->pos+n] : 0;
}
size_t bw_continuation_len(const char *s, size_t n) {
    if(n<2 || s[0]!='\\') return 0;
    if(s[1]=='\n') return 2;
    return n>=3 && s[1]=='\r' && s[2]=='\n' ? 3 : 0;
}
void bw_lex_note_tail(BwLex *l) {
    if(l->pos==l->len && l->src==l->main_src && l->len==l->main_len &&
       l->result->status==BW_PARSE_OK) l->result->trailing_continuation=true;
}
static size_t skip_at(const BwLex *l,size_t pos) {
    size_t n;
    while((n=bw_continuation_len(l->src+pos,l->len-pos))!=0) pos+=n;
    return pos;
}
/* Mark only bytes consumed as continuations in the current context. */
static void advance_to(BwLex *l,size_t end) {
    while(l->pos<end) {
        size_t n=bw_continuation_len(l->src+l->pos,end-l->pos);
        if(!n) { ++l->pos; continue; }
        if(!l->removed) l->removed=bw_lex_alloc(l,l->len,1);
        if(l->removed) memset(l->removed+l->pos,1,n);
        l->pos+=n;
        bw_lex_note_tail(l);
    }
}
static bool join_lines(BwLex *l) {
    size_t start=l->pos;
    advance_to(l,skip_at(l,start));
    return l->pos!=start;
}
static char following(const BwLex *l) {
    size_t p=skip_at(l,l->pos+1);
    return p<l->len?l->src[p]:0;
}
static bool consume(BwLex *l,const char *s) {
    size_t p=l->pos;
    while(*s) {
        if(p==l->len || l->src[p++]!=*s++) return false;
        if(*s) p=skip_at(l,p);
    }
    advance_to(l,p);
    return true;
}
static BwSlice spelling(BwLex *l,size_t start,size_t end,bool copy) {
    size_t n=end-start;
    if(!l->removed || !memchr(l->removed+start,1,n))
        return copy?bw_lex_slice(l,l->src+start,n):(BwSlice){l->src+start,n};
    char *buf=bw_lex_alloc(l,n+1,1);
    if(!buf) return (BwSlice){0};
    size_t used=0;
    for(size_t i=start;i<end;++i) if(!l->removed[i]) buf[used++]=l->src[i];
    return (BwSlice){buf,used};
}
static bool stopped(const BwLex *l) { return l->result->status != BW_PARSE_OK; }
static bool in(char c, const char *s) { return c != 0 && strchr(s,c) != NULL; }
static void incomplete(BwLex *l, const char *msg) { bw_lex_fail(l,BW_PARSE_INCOMPLETE,msg); }
static void expect_char(BwLex *l, char c) {
    if (peek(l,0)==c) ++l->pos;
    else if (l->pos==l->len) incomplete(l,"unexpected EOF in word expansion");
    else bw_lex_fail(l,BW_PARSE_ERROR,"syntax error in word expansion");
}
static void part(BwLex *l, BwWord *w, BwWordPart p) {
    if (!w || stopped(l)) return;
    BwWordPart *q = BW_PUSH(l,w->parts,w->part_count,BwWordPart);
    if (q) *q = p;
    if (p.kind==BW_PART_ESCAPED || p.kind==BW_PART_SQUOTE ||
        p.kind==BW_PART_DQUOTE || p.kind==BW_PART_DOLLAR_SQUOTE) w->has_quotes=true;
}
static void literal(BwLex *l, BwWord *w, BwWordPartKind kind, const char *s, size_t n) {
    BwWordPart p = {0}; p.kind=kind; p.text=bw_lex_slice(l,s,n); part(l,w,p);
}

typedef enum { WORD_NORMAL, WORD_DOUBLE, WORD_HEREDOC, WORD_DELIM, WORD_DELIM_DOUBLE, WORD_SUBSCRIPT, WORD_OFFSET, WORD_REGEX, WORD_PARAM_DQ } WordMode;
static BwWord *read_word(BwLex *l, const char *stops, WordMode mode);
static bool special_param(char c) { return in(c,"@*#?$!-"); }
static BwWord *param_arg(BwLex *l, const char *stops) {
    return read_word(l,stops,WORD_NORMAL);
}
static BwWord *slice_arg(BwLex *l, bool offset) {
    return read_word(l,offset?":}":"}",WORD_OFFSET);
}
static BwWordPart parameter(BwLex *l, bool braced, WordMode enclosing) {
    BwWordPart p={0}; p.kind=BW_PART_PARAM;
    join_lines(l);
    size_t start=l->pos;
    if (braced && peek(l,0)=='#' && following(l)!='}' &&
        (bw_lex_name_start(following(l)) || digit(following(l)) || special_param(following(l)))) {
        p.param.length=true; ++l->pos;
    } else if (braced && peek(l,0)=='!' && following(l)!='}') {
        p.param.indirect=true; ++l->pos;
    }
    join_lines(l);
    size_t name=l->pos;
    if (bw_lex_name_start(peek(l,0))) {
        while (bw_lex_name_char(peek(l,0))) { ++l->pos; join_lines(l); }
    } else if (digit(peek(l,0))) {
        ++l->pos;
        if (braced) { join_lines(l); while (digit(peek(l,0))) { ++l->pos; join_lines(l); } }
    } else if (special_param(peek(l,0))) ++l->pos;
    else { bw_lex_fail(l,peek(l,0)?BW_PARSE_ERROR:BW_PARSE_INCOMPLETE,"bad substitution"); return p; }
    p.param.name=(char *)spelling(l,name,l->pos,true).data;
    join_lines(l);
    if (braced && peek(l,0)=='[') {
        ++l->pos;
        p.param.subscript=read_word(l,"]",WORD_SUBSCRIPT);
        expect_char(l,']'); join_lines(l);
    }
    if (braced && peek(l,0)!='}' && !stopped(l)) {
        static const struct { const char *s; BwParamOp op; } ops[]={
            {":-",BW_PARAM_COLON_MINUS},{"-",BW_PARAM_MINUS},
            {":=",BW_PARAM_COLON_ASSIGN},{"=",BW_PARAM_ASSIGN},
            {":?",BW_PARAM_COLON_QMARK},{"?",BW_PARAM_QMARK},
            {":+",BW_PARAM_COLON_PLUS},{"+",BW_PARAM_PLUS},
            {"##",BW_PARAM_TRIM_LEFT_LONG},{"#",BW_PARAM_TRIM_LEFT},
            {"%%",BW_PARAM_TRIM_RIGHT_LONG},{"%",BW_PARAM_TRIM_RIGHT},
            {"//",BW_PARAM_SUB_ALL},{"/#",BW_PARAM_SUB_PREFIX},{"/%",BW_PARAM_SUB_SUFFIX},{"/",BW_PARAM_SUB_ONE},
            {":",BW_PARAM_SLICE},{"^^",BW_PARAM_UPPER_ALL},{"^",BW_PARAM_UPPER_ONE},
            {",,",BW_PARAM_LOWER_ALL},{",",BW_PARAM_LOWER_ONE}
        };
        size_t i=0;
        while (i<sizeof(ops)/sizeof(ops[0]) && !consume(l,ops[i].s)) ++i;
        if (i==sizeof(ops)/sizeof(ops[0])) {
            bw_lex_fail(l,peek(l,0)?BW_PARSE_ERROR:BW_PARSE_INCOMPLETE,"bad substitution"); return p;
        }
        p.param.op=ops[i].op;
        if (p.param.op==BW_PARAM_SLICE) {
            p.param.offset=slice_arg(l,true);
            p.param.arg_word=p.param.offset;
            if (peek(l,0)==':') { ++l->pos; p.param.len=slice_arg(l,false); }
        } else if (p.param.op>=BW_PARAM_SUB_ONE && p.param.op<=BW_PARAM_SUB_SUFFIX) {
            p.param.arg_word=param_arg(l,"/}");
            if (peek(l,0)=='/') { ++l->pos; p.param.replacement=param_arg(l,"}"); }
        } else if(p.param.op>=BW_PARAM_COLON_MINUS && p.param.op<=BW_PARAM_PLUS &&
                  (enclosing==WORD_DOUBLE || enclosing==WORD_PARAM_DQ))
            p.param.arg_word=read_word(l,"}",WORD_PARAM_DQ);
        else p.param.arg_word=param_arg(l,"}");
    }
    p.text=spelling(l,start,l->pos,true);
    if (braced) expect_char(l,'}');
    return p;
}
BwSlice bw_lex_arith(BwLex *l) {
    size_t start=l->pos; unsigned nested=0;
    if(!bw_lex_enter(l)) return (BwSlice){0};
    while (l->pos<l->len && !stopped(l)) {
        char c=peek(l,0);
        if (c==')' && !nested && following(l)==')') {
            BwSlice s=spelling(l,start,l->pos,true);
            consume(l,"))"); --l->depth; return s;
        }
        if(consume(l,"$(")) {
            join_lines(l);
            if(peek(l,0)=='(') { ++l->pos; (void)bw_lex_arith(l); }
            else { size_t end=l->pos; (void)bw_parse_cmdsub(l,&end); }
            continue;
        }
        if(consume(l,"${")) {
            if(bw_lex_enter(l)) { (void)parameter(l,true,WORD_NORMAL); --l->depth; }
            continue;
        }
        if(c=='"') {
            ++l->pos;
            if(bw_lex_enter(l)) { (void)read_word(l,"\"",WORD_DOUBLE); --l->depth; }
            expect_char(l,'"'); continue;
        }
        if(c=='\'') {
            ++l->pos;
            while(l->pos<l->len && peek(l,0)!='\'') ++l->pos;
            expect_char(l,'\''); continue;
        }
        if(c=='`') {
            ++l->pos;
            while(l->pos<l->len && peek(l,0)!='`') {
                if(join_lines(l)) continue;
                if(peek(l,0)=='\\' && l->pos+1<l->len) ++l->pos;
                ++l->pos;
            }
            expect_char(l,'`'); continue;
        }
        if(join_lines(l)) continue;
        if (c=='(') ++nested;
        else if (c==')' && nested) --nested;
        if (c=='\\' && l->pos+1<l->len) ++l->pos;
        ++l->pos;
    }
    --l->depth;
    incomplete(l,"unexpected EOF in arithmetic expression"); return (BwSlice){0};
}
static int hexval(char c) {
    if (digit(c)) return c-'0';
    if (c>='a' && c<='f') return c-'a'+10;
    if (c>='A' && c<='F') return c-'A'+10;
    return -1;
}
static void sb_char(BwLex *l,BwStrBuf *b,char c) {
    if (!bw_sb_push_char(b,c)) bw_lex_fail(l,BW_PARSE_ERROR,"memory exhausted");
}
static void unicode(BwLex *l,BwStrBuf *b,unsigned v) {
    if (v<=0x7f) sb_char(l,b,(char)v);
    else if (v<=0x7ff) {
        sb_char(l,b,(char)(0xc0|(v>>6))); sb_char(l,b,(char)(0x80|(v&63)));
    } else if (v<=0xffff && !(v>=0xd800 && v<=0xdfff)) {
        sb_char(l,b,(char)(0xe0|(v>>12))); sb_char(l,b,(char)(0x80|((v>>6)&63))); sb_char(l,b,(char)(0x80|(v&63)));
    } else if (v<=0x10ffff && v>0xffff) {
        sb_char(l,b,(char)(0xf0|(v>>18))); sb_char(l,b,(char)(0x80|((v>>12)&63)));
        sb_char(l,b,(char)(0x80|((v>>6)&63))); sb_char(l,b,(char)(0x80|(v&63)));
    }
}
static void ansi_quote(BwLex *l,BwWord *w) {
    BwStrBuf b; bw_sb_init(&b);
    while (l->pos<l->len && peek(l,0)!='\'' && !stopped(l)) {
        char c=l->src[l->pos++];
        if (c=='\\' && l->pos<l->len) {
            c=l->src[l->pos++];
            switch(c) {
            case 'a': c='\a'; break; case 'b': c='\b'; break;
            case 'e': case 'E': c=27; break; case 'f': c='\f'; break;
            case 'n': c='\n'; break; case 'r': c='\r'; break;
            case 't': c='\t'; break; case 'v': c='\v'; break;
            case '\\': case '\'': case '"': case '?': break;
            case 'c':
                if (l->pos<l->len) { c=l->src[l->pos++]; c=(char)(c=='?'?127:((unsigned char)c&31)); }
                else sb_char(l,&b,'\\');
                break;
            case 'x': case 'u': case 'U': {
                unsigned v=0, n=0, max=c=='x'?2u:(c=='u'?4u:8u);
                while(n<max && hexval(peek(l,0))>=0) {
                    v=v*16+(unsigned)hexval(peek(l,0)); ++l->pos; ++n;
                }
                if (!n) { sb_char(l,&b,'\\'); sb_char(l,&b,c); }
                else if (c=='x') sb_char(l,&b,(char)v);
                else unicode(l,&b,v);
                continue;
            }
            default:
                if (c>='0' && c<='7') {
                    unsigned v=(unsigned)(c-'0');
                    for (unsigned i=1;i<3 && peek(l,0)>='0' && peek(l,0)<='7';++i)
                        v=v*8+(unsigned)(l->src[l->pos++]-'0');
                    c=(char)v;
                } else sb_char(l,&b,'\\');
                break;
            }
        }
        sb_char(l,&b,c);
    }
    expect_char(l,'\'');
    const char *nul=b.len?memchr(b.data,0,b.len):NULL;
    literal(l,w,BW_PART_DOLLAR_SQUOTE,b.data?b.data:"",nul?(size_t)(nul-b.data):b.len);
    bw_sb_destroy(&b);
}
static bool plain_mode(WordMode mode) {
    return mode==WORD_NORMAL || mode==WORD_DELIM || mode==WORD_SUBSCRIPT || mode==WORD_OFFSET || mode==WORD_REGEX;
}
static void dollar(BwLex *l,BwWord *w,WordMode mode) {
    size_t raw_start=l->pos++;
    join_lines(l);
    BwWordPart p={0};
    if(mode==WORD_DELIM || mode==WORD_DELIM_DOUBLE) {
        if(mode==WORD_DELIM && peek(l,0)=='\'') {
            ++l->pos; ansi_quote(l,w); return;
        }
        if(consume(l,"((")) { (void)bw_lex_arith(l); }
        else if(peek(l,0)=='(') { ++l->pos; size_t end=l->pos; (void)bw_parse_cmdsub(l,&end); }
        else if(peek(l,0)=='{') {
            ++l->pos;
            if(bw_lex_enter(l)) { (void)parameter(l,true,WORD_NORMAL); --l->depth; }
        }
        BwWordPart delim={0}; delim.kind=BW_PART_LITERAL;
        delim.text=spelling(l,raw_start,l->pos,true); part(l,w,delim);
        return;
    }
    if (consume(l,"((")) {
        p.kind=BW_PART_ARITH; p.text=bw_lex_arith(l); part(l,w,p);
    } else if (peek(l,0)=='(') {
        ++l->pos; size_t start=l->pos,end=start;
        if (bw_parse_cmdsub(l,&end)) {
            p.kind=BW_PART_CMDSUB; p.text=bw_lex_slice(l,l->src+start,end-start); part(l,w,p);
        }
    } else if (peek(l,0)=='{') {
        ++l->pos;
        if(bw_lex_enter(l)) { p=parameter(l,true,mode); --l->depth; part(l,w,p); }
    } else if (peek(l,0)=='\'' && plain_mode(mode)) {
        ++l->pos; ansi_quote(l,w);
    } else if (bw_lex_name_start(peek(l,0)) || digit(peek(l,0)) || special_param(peek(l,0))) {
        p=parameter(l,false,mode); part(l,w,p);
    } else literal(l,w,BW_PART_LITERAL,"$",1);
}
static void backtick(BwLex *l,BwWord *w) {
    ++l->pos; BwStrBuf b; bw_sb_init(&b);
    while(l->pos<l->len && peek(l,0)!='`' && !stopped(l)) {
        if(join_lines(l)) continue;
        char c=l->src[l->pos++];
        if(c=='\\' && in(peek(l,0),"$`\\")) {
            c=l->src[l->pos++];
        }
        sb_char(l,&b,c);
    }
    expect_char(l,'`'); literal(l,w,BW_PART_CMDSUB,b.data?b.data:"",b.len);
    bw_sb_destroy(&b);
}
typedef struct { unsigned brackets, parens, ternary; } Nest;
static bool word_stop(char c,const char *stops,WordMode mode,Nest n) {
    if(mode==WORD_SUBSCRIPT && n.brackets) return false;
    if(mode==WORD_REGEX && c==')' && (n.brackets || n.parens)) return false;
    if(mode==WORD_OFFSET && (n.brackets || n.parens || (c==':' && n.ternary))) return false;
    return in(c,stops);
}
static void nest_char(Nest *n,char c,WordMode mode) {
    if(mode!=WORD_SUBSCRIPT && mode!=WORD_OFFSET && mode!=WORD_REGEX) return;
    if(c=='[') ++n->brackets;
    else if(c==']' && n->brackets) --n->brackets;
    else if(c=='(') ++n->parens;
    else if(c==')' && n->parens) --n->parens;
    else if(!n->parens && !n->brackets && c=='?') ++n->ternary;
    else if(!n->parens && !n->brackets && c==':' && n->ternary) --n->ternary;
}
/* 与命令替换复用递归解析器，完整覆盖嵌套语法和 here-document。 */
static bool procsub_start(const BwLex *l, WordMode mode) {
    return (mode==WORD_NORMAL || mode==WORD_DELIM || mode==WORD_SUBSCRIPT || mode==WORD_REGEX) &&
        in(peek(l,0),"<>") && following(l)=='(';
}
static BwWord *read_word(BwLex *l,const char *stops,WordMode mode) {
    Nest nest={0};
    BwWord *w=BW_NEW(l,BwWord);
    if (!w) return NULL;
    while(l->pos<l->len && !stopped(l) && (!word_stop(peek(l,0),stops,mode,nest) || procsub_start(l,mode))) {
        char c=peek(l,0);
        if(procsub_start(l,mode)) {
            size_t op=l->pos;
            ++l->pos; join_lines(l); ++l->pos;
            size_t start=l->pos,end=start;
            if(bw_parse_cmdsub(l,&end)) {
                if(mode==WORD_DELIM) {
                    BwWordPart delim={0}; delim.kind=BW_PART_LITERAL;
                    delim.text=spelling(l,op,l->pos,true); part(l,w,delim);
                }
                else literal(l,w,c=='<'?BW_PART_PROCSUB_IN:BW_PART_PROCSUB_OUT,l->src+start,end-start);
            }
        } else if(c=='\\') {
            if(join_lines(l)) continue;
            ++l->pos;
            if(l->pos==l->len) { incomplete(l,"unexpected EOF after backslash"); break; }
            char d=peek(l,0);
            if (((mode==WORD_DOUBLE || mode==WORD_DELIM_DOUBLE || mode==WORD_PARAM_DQ) && !in(d,"$\\\"`")) || (mode==WORD_HEREDOC && !in(d,"$\\`"))) {
                literal(l,w,BW_PART_LITERAL,"\\",1);
            } else {
                uint32_t cp;
                size_t count=bw_utf8_decode(l->src+l->pos,l->len-l->pos,&cp);
                literal(l,w,BW_PART_ESCAPED,l->src+l->pos,count); l->pos+=count;
            }
        } else if(c=='\'' && plain_mode(mode)) {
            size_t start=++l->pos;
            while(l->pos<l->len && peek(l,0)!='\'') ++l->pos;
            literal(l,w,BW_PART_SQUOTE,l->src+start,l->pos-start); expect_char(l,'\'');
        } else if(c=='"' && (plain_mode(mode) || mode==WORD_PARAM_DQ)) {
            ++l->pos;
            if(!bw_lex_enter(l)) break;
            BwWordPart p={0}; p.kind=BW_PART_DQUOTE; p.quoted=read_word(l,"\"",mode==WORD_DELIM?WORD_DELIM_DOUBLE:WORD_DOUBLE);
            --l->depth; expect_char(l,'"'); part(l,w,p);
        } else if(c=='$') dollar(l,w,mode);
        else if(c=='`' && mode!=WORD_DELIM && mode!=WORD_DELIM_DOUBLE) backtick(l,w);
        else if(c=='~' && mode==WORD_NORMAL && !w->part_count) {
            size_t start=l->pos++;
            join_lines(l);
            while(l->pos<l->len && !in(peek(l,0),"/:$\"`'\\") && !in(peek(l,0),stops) && !procsub_start(l,mode)) {
                ++l->pos; join_lines(l);
            }
            BwWordPart tilde={0};
            tilde.kind=procsub_start(l,mode)?BW_PART_LITERAL:BW_PART_TILDE;
            tilde.text=spelling(l,start,l->pos,true); part(l,w,tilde);
        } else {
            size_t start=l->pos++;
            nest_char(&nest,c,mode);
            join_lines(l);
            while(l->pos<l->len && !word_stop(peek(l,0),stops,mode,nest) &&
                  !procsub_start(l,mode) && !in(peek(l,0),"$`\\") &&
                  !(plain_mode(mode) && in(peek(l,0),"'"))) {
                if ((plain_mode(mode) || mode==WORD_PARAM_DQ) && peek(l,0)=='"') break;
                nest_char(&nest,peek(l,0),mode);
                ++l->pos; join_lines(l);
            }
            BwWordPart plain={0}; plain.kind=BW_PART_LITERAL;
            plain.text=spelling(l,start,l->pos,true); part(l,w,plain);
        }
    }
    return w;
}
BwWord *bw_lex_word(BwLex *l,const char *stops,bool whole,bool heredoc) {
    return read_word(l,whole?"":stops,heredoc?WORD_HEREDOC:WORD_NORMAL);
}
BwWord *bw_lex_span(BwLex *l,const char *s,size_t n,bool heredoc) {
    BwLex sub=*l; sub.src=s; sub.len=n; sub.pos=0; sub.removed=NULL; sub.main_src=NULL;
    return bw_lex_word(&sub,"",true,heredoc);
}
BwToken bw_lex_next(BwLex *l) {
    BwToken t={0}; t.fd=-1;
    while(l->pos<l->len && !stopped(l)) {
        if(in(peek(l,0)," \t")) ++l->pos;
        else if(join_lines(l)) continue;
        else if(peek(l,0)=='#') while(l->pos<l->len && peek(l,0)!='\n') ++l->pos;
        else break;
    }
    t.raw=l->src+l->pos;
    if(l->pos==l->len || stopped(l)) return t;
    size_t start=l->pos, p=start;
    while(p<l->len && digit(l->src[p])) p=skip_at(l,p+1);
    size_t after=p<l->len?skip_at(l,p+1):p;
    if(p>start && p<l->len && in(l->src[p],"<>") && !l->cond_mode &&
        !(after<l->len && l->src[after]=='(')) {
        int fd=0;
        for(size_t i=start;i<p;i=skip_at(l,i+1)) {
            int d=l->src[i]-'0';
            if(fd>(INT_MAX-d)/10) { bw_lex_fail(l,BW_PARSE_ERROR,"file descriptor out of range"); return t; }
            fd=fd*10+d;
        }
        t.fd=fd; advance_to(l,p);
    }
    if(l->regex_mode) {
        l->regex_mode=false;
        if(!in(peek(l,0),"\n)")) {
            t.kind=TK_WORD;
            t.word=read_word(l," \t\n)",WORD_REGEX);
            goto done;
        }
    }
    static const struct { const char *s; BwRedirKind k; } redirs[]={
        {"&>>",BW_REDIR_BOTH_APPEND},{"&>",BW_REDIR_BOTH},
        {"<<<",BW_REDIR_HERESTRING},{"<<-",BW_REDIR_HEREDOC_STRIP},{"<<",BW_REDIR_HEREDOC},
        {">>",BW_REDIR_APPEND},{">|",BW_REDIR_CLOBBER},{"<>",BW_REDIR_RDWR},
        {"<&",BW_REDIR_DUP_IN},{">&",BW_REDIR_DUP_OUT},{"<",BW_REDIR_IN},{">",BW_REDIR_OUT}
    };
    if(!l->cond_mode && !procsub_start(l,WORD_NORMAL)) for(size_t i=0;i<sizeof(redirs)/sizeof(redirs[0]);++i) {
        if(consume(l,redirs[i].s)) {
            t.kind=TK_REDIR; t.redir=redirs[i].k; goto done;
        }
    }
    static const struct { const char *s; BwTokenKind k; } tokens[]={
        {";;&",TK_CONT},{";;",TK_DSEMI},{";&",TK_FALL},{"&&",TK_AND},{"||",TK_OR},
        {"|&",TK_PIPE_ERR},{"\n",TK_NL},{";",TK_SEMI},{"&",TK_AMP},{"|",TK_PIPE},{"(",TK_LP},{")",TK_RP}
    };
    if(!l->cond_mode && consume(l,"((")) {
        t.kind=TK_ARITH;
        t.spelling=bw_lex_arith(l);
        t.len=l->pos-start; return t;
    }
    for(size_t i=0;i<sizeof(tokens)/sizeof(tokens[0]);++i) {
        if(consume(l,tokens[i].s)) { t.kind=tokens[i].k; goto done; }
    }
    t.kind=TK_WORD;
    if(l->cond_mode && in(peek(l,0),"<>") && !procsub_start(l,WORD_NORMAL)) {
        t.word=BW_NEW(l,BwWord);
        literal(l,t.word,BW_PART_LITERAL,l->src+l->pos,1);
        ++l->pos; goto done;
    }
    /* 数组赋值/下标中的空白、括号和展开属于同一词。 */
    if(l->assignment_mode && !l->cond_mode && !l->delim_mode && bw_lex_name_start(peek(l,0))) {
        size_t id=skip_at(l,l->pos+1);
        while(id<l->len && bw_lex_name_char(l->src[id])) id=skip_at(l,id+1);
        if(id<l->len && l->src[id]=='[') {
            BwParseResult probe_result={0};
            BwLex probe=*l; probe.pos=id+1; probe.result=&probe_result;
            (void)read_word(&probe,"]",WORD_SUBSCRIPT);
            size_t end=probe.pos;
            if(probe_result.status==BW_PARSE_OK && end<l->len && l->src[end]==']') {
                size_t eq=skip_at(l,end+1);
                if(eq<l->len && l->src[eq]=='+') eq=skip_at(l,eq+1);
                if(eq<l->len && l->src[eq]=='=') {
                    l->removed=probe.removed;
                    advance_to(l,id+1);
                    l->pos=end;
                    advance_to(l,eq+1);
                    t.word=read_word(l," \t\n;&|()<>",WORD_NORMAL);
                    if(t.word) {
                        /* 原始下标交由赋值解析器拆解；这一步只确定词边界。 */
                        BwWordPart prefix={0}; prefix.kind=BW_PART_LITERAL;
                        prefix.text=spelling(l,start,eq+1,true);
                        BwWordPart *parts=bw_lex_alloc(l,(t.word->part_count+1)*sizeof(*parts),_Alignof(BwWordPart));
                        if(parts) {
                            parts[0]=prefix;
                            if(t.word->part_count) memcpy(parts+1,t.word->parts,t.word->part_count*sizeof(*parts));
                            t.word->parts=parts; ++t.word->part_count;
                        }
                    }
                    goto done;
                }
            }
            /* Failed lookahead must not leave marks in a shared source map. */
            if(l->removed) memset(l->removed+id,0,end-id);
            if(l->probe_mode && l->src==l->main_src && end==l->len &&
               (probe_result.status==BW_PARSE_INCOMPLETE || probe_result.trailing_continuation)) {
                l->pos=end;
                incomplete(l,"continued array assignment");
                goto done;
            }
        }
    }
    t.word=read_word(l," \t\n;&|()<>",l->delim_mode?WORD_DELIM:WORD_NORMAL);
done:
    /* A partial operator may still change kind on the next physical line. */
    if(l->probe_mode && l->src==l->main_src && l->pos<l->len &&
       (t.kind==TK_LP || t.kind==TK_SEMI || t.kind==TK_PIPE || t.kind==TK_AMP ||
        t.kind==TK_DSEMI || t.kind==TK_REDIR) && skip_at(l,l->pos)==l->len) {
        join_lines(l);
        incomplete(l,"continued operator");
    }
    t.len=l->pos-start;
    t.spelling=spelling(l,start,l->pos,false);
    return t;
}
