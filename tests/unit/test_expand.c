#include "expand/bw_expand.h"
#include "expand/bw_regex.h"
#include "frontend/bw_lexer.h"
#include "pal/bw_pal.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { char i[32],x[128],ifs[32]; bool xset,ifsset; size_t argc, procsubs; } Vars;
static bool name_is(const char *s,size_t n,const char *v) { return strlen(v)==n&&!memcmp(s,v,n); }
static bool get(const char *s,size_t n,const char *sub,BwStrBuf *out,bool *set,void *ud) {
    Vars *v=ud; const char *p=NULL;
    if(name_is(s,n,"i")) p=v->i;
    if(name_is(s,n,"x")&&v->xset) p=v->x;
    if(name_is(s,n,"IFS")&&v->ifsset) p=v->ifs;
    if(name_is(s,n,"arr")&&sub&&!strcmp(sub,"1")) p="42";
    *set=p!=NULL;
    return !p||bw_sb_append_cstr(out,p);
}
static bool set(const char *s,size_t n,const char *sub,const char *val,size_t k,void *ud) {
    Vars *v=ud; (void)sub;
    char *dest=NULL; size_t cap=0;
    if(name_is(s,n,"i")) { dest=v->i; cap=sizeof v->i; }
    if(name_is(s,n,"x")) { dest=v->x; cap=sizeof v->x; v->xset=true; }
    if(!dest||k>=cap) return false;
    memcpy(dest,val,k); dest[k]=0; return true;
}
static bool arr(const char *s,size_t n,BwStrList *l,bool *isset,void *ud) {
    Vars *v=ud;
    *isset=name_is(s,n,"@")||name_is(s,n,"*")||name_is(s,n,"arr");
    if(!*isset) return true;
    for(size_t i=0;i<v->argc;++i) {
        const char *args[]={"one two","","three"};
        if(!bw_strlist_push(l,args[i],strlen(args[i]))) return false;
    }
    return true;
}
static bool cmd(const char *s,size_t n,BwStrBuf *out,int *status,void *ud) {
    Vars *v=ud; *status=0;
    if(name_is(s,n,"i")) return bw_sb_appendf(out,"%s\n\n",v->i);
    return bw_sb_append_cstr(out,"cmd\n\n");
}
static bool proc(bool for_read,const char *s,size_t n,BwStrBuf *out,void *ud) {
    Vars *v=ud;
    if (v->procsubs++==0) {
        assert(for_read && name_is(s,n,"echo one") && !strcmp(v->i,"1"));
        return bw_sb_append_cstr(out,"/tmp/a b[*]?");
    }
    assert(!for_read && name_is(s,n,"echo two") && !strcmp(v->i,"2"));
    return bw_sb_append_cstr(out,"\\\\.\\pipe\\a b[*]?");
}
static bool home(const char *u,BwStrBuf *out,void *ud) {
    (void)ud; return !*u&&bw_sb_append_cstr(out,"/home/user");
}
static BwWord *parse(BwArena *a,const char *s,bool heredoc) {
    BwParseResult r={0}; BwLex l={0}; l.arena=a; l.src=s; l.len=strlen(s); l.result=&r; l.opts.max_depth=128;
    BwWord *w=bw_lex_word(&l,"",true,heredoc);
    assert(r.status==BW_PARSE_OK); assert(w); return w;
}
static void check(BwExpandHooks *h,const char *s,size_t n,const char *const *expected) {
    BwArena a; bw_arena_init(&a,4096);
    BwWord *w=parse(&a,s,false); BwStrList l={0}; char err[256];
    BwExpandStatus status=bw_expand_words(&w,1,h,&l,err,sizeof err);
    if(status||l.count!=n) fprintf(stderr,"展开失败：%s，状态 %d，数量 %zu（预期 %zu）%s\n",s,status,l.count,n,err);
    assert(status==BW_EXP_OK&&l.count==n);
    for(size_t i=0;i<n;++i) {
        if(strcmp(l.items[i],expected[i])) fprintf(stderr,"展开 %s：实际 [%s] 预期 [%s]\n",s,l.items[i],expected[i]);
        assert(!strcmp(l.items[i],expected[i]));
    }
    bw_strlist_destroy(&l); bw_arena_destroy(&a);
}
#define CHECK(s,...) check(&h,s,sizeof((const char *[]){__VA_ARGS__})/sizeof(char *),(const char *[]){__VA_ARGS__})
static void arith(void) {
    struct { const char *s; int64_t val; BwArithStatus status; } cases[]={
        {"2+3*4",14,0},{"2**3**2",512,0},{"-2**2",4,0},{"077+0xff+16#ff",573,0},
        {"0 && 1/0",0,0},{"1 || 1/0",1,0},{"0?1/0:5",5,0},{"1?2:1/0",2,0},
        {"1,2,3",3,0},{"1==1 && 2!=3 && 4>=4 && 5>4 && 1<2 && 2<=2",1,0},{"~0", -1,0},{"!0",1,0},{"4&6|1^2",7,0},{"-8>>2",-2,0},{"1<<63",INT64_MIN,0},
        {"9223372036854775807+1",INT64_MIN,0},{"-9223372036854775808/-1",0,BW_ARITH_ERR_OVERFLOW},
        {"1/0",0,BW_ARITH_ERR_DIV_ZERO},{"1%0",0,BW_ARITH_ERR_DIV_ZERO},{"08",0,BW_ARITH_ERR_SYNTAX}
    };
    for(size_t i=0;i<sizeof cases/sizeof *cases;++i) {
        int64_t v; BwArithStatus st=bw_arith_eval(cases[i].s,strlen(cases[i].s),NULL,&v,NULL,0);
        if(st!=cases[i].status||(!st&&v!=cases[i].val)) fprintf(stderr,"算术失败：%s (%d, %lld)\n",cases[i].s,st,(long long)v);
        assert(st==cases[i].status); if(!st) assert(v==cases[i].val);
    }
}
static void patterns(void) {
    assert(bw_pattern_match("a*[[:digit:]]",13,"abc7",4,false));
    assert(bw_pattern_match("[!a-z]?",7,"Zx",2,false));
    assert(bw_pattern_match("a\\*b",4,"a*b",3,false));
    assert(bw_pattern_match("A?",2,"ab",2,true));
    assert(!bw_pattern_match("a*",2,"b",1,false));
    assert(bw_pattern_match("[甲乙]",strlen("[甲乙]"),"甲",strlen("甲"),false));
    assert(!bw_pattern_match("[甲乙]",strlen("[甲乙]"),"丙",strlen("丙"),false));
    BwStrList l={0}; BwStrBuf cwd={0}; assert(bw_pal_getcwd(&cwd));
    assert(bw_glob_expand(cwd.data,"src/expand/bw_*.h",17,false,false,false,&l));
    assert(l.count>=4); bw_strlist_destroy(&l);
    assert(bw_glob_expand(cwd.data,"src/**/bw_arith.h",17,true,false,false,&l));
    assert(l.count==1&&!strcmp(l.items[0],"src/expand/bw_arith.h")); bw_strlist_destroy(&l);
    assert(bw_glob_expand(cwd.data,"src/**/",strlen("src/**/"),true,false,false,&l));
    assert(l.count>=4);
    for(size_t i=0;i<l.count;++i) assert(l.items[i][strlen(l.items[i])-1]=='/');
    bw_strlist_destroy(&l); bw_sb_destroy(&cwd);
}
static void regex(void) {
    BwRegexGroup g[4]; size_t n;
    const char *p="^(ab|a)([[:digit:]]{2,3})$";
    assert(bw_regex_ere_match(p,strlen(p),"ab123",5,false,g,4,&n)==BW_REGEX_MATCH);
    assert(n==3&&g[0].end==5&&g[1].start==0&&g[1].end==2&&g[2].start==2&&g[2].end==5);
    assert(bw_regex_ere_match("a|ab",4,"zabz",4,false,g,4,&n)==BW_REGEX_MATCH);
    assert(g[0].start==1&&g[0].end==3);
    assert(bw_regex_ere_match("(a|aa)(a*)",strlen("(a|aa)(a*)"),"aaa",3,false,g,4,&n)==BW_REGEX_MATCH);
    assert(g[1].end==2&&g[2].start==2);
    assert(bw_regex_ere_match("a.+b?",5,"Axyz",4,true,g,4,&n)==BW_REGEX_MATCH);
    assert(bw_regex_ere_match("(",1,"",0,false,g,4,&n)==BW_REGEX_ERR_SYNTAX);
    const char *bad="^(a|aa)*b$";
    assert(bw_regex_ere_match(bad,strlen(bad),"aaaaaaaaaaaaaaaaaaaaaaaaaaaa",28,false,g,4,&n)==BW_REGEX_ERR_LIMIT);
    assert(bw_regex_ere_match(bad,strlen(bad),"aaaaaaaaaaaaaaaaaaaaaaaaaaaa",28,false,g,1,&n)==BW_REGEX_NOMATCH);
    const char *patterns[]={"(a?)*","(a*)*","(|a)*","(a|)","(^$)","(a|aa)*b$","(ab|a)b?",
                            "(a{1,3})b","([a-z]+)","(a.*x|b)","(a|ab)+","(^a|b$)"};
    const char *texts[]={"","a","ba","ab","aaa","b","xab","abab","abba","abx"};
    for(size_t i=0;i<sizeof(patterns)/sizeof(*patterns);++i) {
        for(size_t j=0;j<sizeof(texts)/sizeof(*texts);++j) {
            const char *pat=patterns[i],*s=texts[j];
            for(size_t off=0;off<=strlen(s);++off) {
                BwRegexGroup fast;
                BwRegexStatus st=bw_regex_ere_match_from(pat,strlen(pat),s,strlen(s),off,false,g,4,NULL);
                assert(st<=BW_REGEX_NOMATCH);
                assert(bw_regex_ere_match_from(pat,strlen(pat),s,strlen(s),off,false,&fast,1,NULL)==st);
                assert(fast.matched==g[0].matched && fast.start==g[0].start && fast.end==g[0].end);
            }
        }
    }
    char longline[102400];
    memset(longline,'x',sizeof(longline));
    memcpy(longline+sizeof(longline)-6,"needle",6);
    assert(bw_regex_ere_match("needle",6,longline,sizeof(longline),false,g,1,NULL)==BW_REGEX_MATCH);
    assert(g[0].start==sizeof(longline)-6);
    assert(bw_regex_ere_match("a|b|c|d",7,longline,15000,false,g,1,NULL)==BW_REGEX_NOMATCH);
    assert(bw_regex_ere_match(longline,5000,longline,5000,false,g,1,NULL)==BW_REGEX_MATCH);
    assert(bw_regex_ere_match("x\0A",3,"xx\0a",4,true,g,1,NULL)==BW_REGEX_MATCH && g[0].start==1);
    BwRegexError error;
    const char *bomb="(a{32767}){32767}";
    assert(!bw_regex_compile(bomb,strlen(bomb),0,&error) && error==BW_RX_COMPILE_LIMIT);
    /* 大扇出 SPLIT 与多分支汇聚，防止 NFA pending/out 越界。 */
    const char *fanout="(a?){25}|(b?){25}|a|a|a|a|a|a|a|a|a|a";
    assert(bw_regex_ere_match(fanout,strlen(fanout),"aaaaaaaaaaaaaaaaaaaaaaaaa",25,false,g,1,NULL)==BW_REGEX_MATCH);
    /* 流式布尔匹配器在逐字节切分下与整串执行完全等价（含字面量、NFA、-w、-x、^/$、UTF-8）。 */
    const struct { const char *pat; unsigned flags; const char *text; } stream_cases[]={
        {"needle",BW_RX_FIXED,"xxneedle yy"},
        {"needle",BW_RX_FIXED|BW_RX_WORD,"xneedle needle!"},
        {"needle",BW_RX_FIXED|BW_RX_WORD,"xneedle"},
        {"aa",BW_RX_FIXED|BW_RX_WORD,"aaa"},
        {"exact",BW_RX_FIXED|BW_RX_LINE,"exact"},
        {"exact",BW_RX_FIXED|BW_RX_LINE,"exact!"},
        {"",BW_RX_FIXED|BW_RX_WORD,"a"},
        {"",BW_RX_FIXED|BW_RX_WORD,"a "},
        {"^foo.*bar$",0,"foo中bar"},
        {"^foo.*bar$",0,"xfoo中bar"},
        {"foo|foo-bar",BW_RX_WORD,"foo-barx foo-bar"},
        {"中.文",0,"a中x文b"}
    };
    BwRegexScratch scratch={0};
    for(size_t i=0;i<sizeof(stream_cases)/sizeof(*stream_cases);++i) {
        BwRegex *rx=bw_regex_compile(stream_cases[i].pat,strlen(stream_cases[i].pat),stream_cases[i].flags,&error);
        assert(rx);
        const char *tx=stream_cases[i].text;
        size_t tlen=strlen(tx);
        BwRegexStatus expect=bw_regex_exec(rx,&scratch,tx,tlen,0,NULL,0,NULL);
        BwRegexStream *st=bw_regex_stream_new(rx);
        assert(st);
        BwRegexStatus got=BW_REGEX_NOMATCH;
        for(size_t j=0;j<tlen;++j)
            got=bw_regex_stream_feed(st,tx+j,1,false);
        got=bw_regex_stream_feed(st,"",0,true);
        assert(got==expect);
        bw_regex_stream_free(st);
        bw_regex_free(rx);
    }
    bw_regex_scratch_destroy(&scratch);
    assert(bw_regex_ere_match("^b$",3,"ab",2,false,g,4,&n)==BW_REGEX_NOMATCH);
    assert(bw_regex_ere_match_from("^a|z",4,"aaz",3,1,false,g,4,&n)==BW_REGEX_MATCH);
    assert(g[0].start==2 && g[0].end==3);
    assert(bw_regex_ere_match_from("^a",2,"aa",2,1,false,g,4,&n)==BW_REGEX_NOMATCH);
    assert(bw_regex_ere_match_from("$",1,"aa",2,2,false,g,4,&n)==BW_REGEX_MATCH);
    assert(g[0].start==2 && g[0].end==2);
}
int main(void) {
    arith(); patterns(); regex();
    Vars v={.i="0"}; BwExpandHooks h={.get_var=get,.set_var=set,.get_array_all=arr,.run_cmdsub=cmd,.run_procsub=proc,.get_home=home,.userdata=&v,.braceexpand=true};
    CHECK("\"$((i+=1))${i}\"","11");
    CHECK("\"$((i++))$(i)$i\"","122");
    CHECK("$((arr[1]+1))","43");
    CHECK("\"$((i=4,i*=2,++i,i--))$i\"","98");
    CHECK("\"$((i<<=1,i|=3,i^=1,i&=31,i-=1,i/=2,i%=5))\"","3");
    check(&h,"\"$@\"",0,NULL);
    CHECK("\"\"","");
    CHECK("\"a$@b\"","ab");
    v.argc=3;
    CHECK("\"$@\"","one two","","three");
    CHECK("\"a$@b\"","aone two","","threeb");
    CHECK("\"$*\"","one two  three");
    CHECK("$@","one","two","three");
    CHECK("\"${#@}\"","3");
    CHECK("\"${arr[@]}\"","one two","","three");
    CHECK("\"${#arr[@]}\"","3");
    CHECK("\"${arr[@]^^}\"","ONE TWO","","THREE");
    CHECK("\"${arr[@]:1:2}\"","","three");
    CHECK("\"${@:2:2}\"","","three");
    CHECK("\"${x:-def}\"","def");
    CHECK("\"${x-def}\"","def");
    CHECK("\"${x:=foo}\"","foo");
    CHECK("\"${x+alt}\"","alt");
    CHECK("\"${x:+alt}\"","alt");
    CHECK("\"${x=bar}\"","foo");
    CHECK("\"${x?err}\"","foo");
    CHECK("\"${x:?err}\"","foo");
    strcpy(v.x,""); CHECK("\"${x-def}\"","");
    CHECK("\"${x:-def}\"","def");
    CHECK("\"${x+alt}\"","alt");
    CHECK("\"${x:+alt}\"","");
    strcpy(v.x,"abcabc");
    CHECK("\"${x#a*c}\"","abc");
    CHECK("\"${x##a*c}\"","");
    CHECK("\"${x%a*c}\"","abc");
    CHECK("\"${x%%a*c}\"","");
    CHECK("\"${x/b/X}\"","aXcabc");
    CHECK("\"${x//b/X}\"","aXcaXc");
    CHECK("\"${x//b/&X}\"","abXcabXc");
    CHECK("\"${x//b/\\&}\"","a&ca&c");
    CHECK("\"${x//}\"","abcabc");
    CHECK("\"${x/#a/X}\"","Xbcabc");
    CHECK("\"${x/%c/X}\"","abcabX");
    CHECK("\"${x: -4:2}\"","ca");
    CHECK("\"${x:1:-1}\"","bcab");
    CHECK("\"${x^}\"","Abcabc");
    CHECK("\"${x^^[ab]}\"","ABcABc");
    CHECK("\"${#x}\"","6");
    strcpy(v.x,"ABCABC");
    CHECK("\"${x,}\"","aBCABC");
    CHECK("\"${x,,}\"","abcabc");
    strcpy(v.x," a  b \t c ");
    CHECK("$x","a","b","c");
    strcpy(v.x,"a ");
    CHECK("$x\"\"","a","");
    strcpy(v.x," a");
    CHECK("\"\"$x","","a");
    strcpy(v.x," a  b \t c ");
    CHECK("pre${x}post","pre","a","b","c","post");
    CHECK("\"$x\""," a  b \t c ");
    v.ifsset=true; strcpy(v.ifs,": ");
    strcpy(v.x," :a:: b: ");
    CHECK("$x","","a","","b");
    strcpy(v.ifs,""); CHECK("$x"," :a:: b: ");
    strcpy(v.ifs,"、");
    strcpy(v.x,"甲、乙、、丙");
    CHECK("$x","甲","乙","","丙");
    v.ifsset=false;
    CHECK("x{a,b}{1,2}","xa1","xa2","xb1","xb2");
    CHECK("{03..01}","03","02","01");
    CHECK("{a..e..2}","a","c","e");
    CHECK("~","/home/user");
    CHECK("{~,x}","/home/user","x");
    CHECK("x{a,{b,c}}","xa","xb","xc");
    CHECK("$(x)","cmd");
    strcpy(v.i,"0"); v.ifsset=false; h.nullglob=true;
    CHECK("$((i+=1))--arg=<(echo one)$((i+=1))>(echo two)","1--arg=/tmp/a b[*]?2\\\\.\\pipe\\a b[*]?");
    assert(v.procsubs==2);
    CHECK("\"<(literal)\"","<(literal)");
    assert(v.procsubs==2);
    BwArena a; bw_arena_init(&a,4096); BwStrBuf b={0};
    strcpy(v.x,"a b");
    assert(bw_expand_redir(parse(&a,"$x",false),&h,&b,NULL,0)==BW_EXP_ERR_AMBIGUOUS_REDIR);
    assert(bw_expand_redir(parse(&a,"/dev/null",false),&h,&b,NULL,0)==BW_EXP_OK&&!strcmp(b.data,"NUL"));
    bw_sb_clear(&b);
    assert(bw_expand_heredoc(parse(&a,"\"$x\"\n",true),&h,&b,NULL,0)==BW_EXP_OK&&!strcmp(b.data,"\"a b\"\n"));
    bw_sb_clear(&b); v.xset=false;
    assert(bw_expand_single(parse(&a,"${x:?oops}",false),&h,true,&b,NULL,0)==BW_EXP_ERR_UNBOUND);
    h.nounset=true;
    assert(bw_expand_single(parse(&a,"$x",false),&h,true,&b,NULL,0)==BW_EXP_ERR_UNBOUND);
    bw_sb_destroy(&b); bw_arena_destroy(&a);
    puts("展开测试通过"); return 0;
}
