#include "builtins/bw_builtin_internal.h"
#include "base/bw_utf8.h"

/* 返回停止输出的 \c；unknown 转义保留反斜杠。 */
static bool escapes(BwStrBuf *out,const char *s,bool argument,bool *stop)
{
    while(*s) {
        char c=*s++;
        if(c!='\\'||!*s) {if(!bw_sb_push_char(out,c)) return false;continue;}
        c=*s++;
        unsigned value=0;int max=0,base=8;
        switch(c) {
        case 'a':c='\a';break;case 'b':c='\b';break;case 'e':case 'E':c=27;break;
        case 'f':c='\f';break;case 'n':c='\n';break;case 'r':c='\r';break;
        case 't':c='\t';break;case 'v':c='\v';break;case '\\':break;
        case 'c':if(argument) {*stop=true;return true;}
            if(!bw_sb_push_char(out,'\\')) return false;
            break;
        case 'x':base=16;max=2;break;
        case 'u':case 'U':base=16;max=c=='u'?4:8;break;
        default:
            if(c>='0'&&c<='7') {max=3;if(argument&&c=='0') {} else {value=(unsigned)(c-'0');--max;}}
            else {if(!bw_sb_push_char(out,'\\')) return false;}
            break;
        }
        if(max) {
            int n=0;
            for(;n<max&&*s;++n) {
                unsigned d=(unsigned char)*s;
                if(d>='0'&&d<='9') d-='0';
                else if(d>='a'&&d<='f') d=d-'a'+10;
                else if(d>='A'&&d<='F') d=d-'A'+10;
                else break;
                if(d>=(unsigned)base) break;
                value=value*(unsigned)base+d;++s;
            }
            if((c=='x'||c=='u'||c=='U')&&!n) {
                if(!bw_sb_push_char(out,'\\')||!bw_sb_push_char(out,c)) return false;
                continue;
            }
            if(c=='u'||c=='U') {
                char bytes[4];size_t len=bw_utf8_encode(value,bytes);
                if(!argument&&value=='%'&&!bw_sb_push_char(out,'%')) return false;
                if(!bw_sb_append(out,bytes,len)) return false;
                continue;
            }
            c=(char)value;
        }
        if(!argument&&c=='%'&&!bw_sb_push_char(out,c)) return false;
        if(!bw_sb_push_char(out,c)) return false;
    }
    return true;
}
BI(echo)
{
    bool newline=true,escape=false,stop=false;int i=1;
    for(;i<argc&&argv[i][0]=='-'&&argv[i][1];++i) {
        if(argv[i][1+strspn(argv[i]+1,"neE")]) break;
        for(const char *p=argv[i]+1;*p;++p) {
            if(*p=='n') newline=false;else escape=*p=='e';
        }
    }
    BwStrBuf out={0};bool ok=true;
    for(int j=i;j<argc&&ok&&!stop;++j) {
        if(j!=i) ok=bw_sb_push_char(&out,' ');
        if(ok) ok=escape?escapes(&out,argv[j],true,&stop):bw_sb_append_cstr(&out,argv[j]);
    }
    if(ok&&newline&&!stop) ok=bw_sb_push_char(&out,'\n');
    if(ok) ok=write_buf(sh,1,&out);
    bw_sb_destroy(&out);return result(!ok);
}
static bool shell_quote(BwStrBuf *out,const char *s)
{
    if(!*s) return bw_sb_append_cstr(out,"''");
    bool control=false;
    for(const unsigned char *p=(const unsigned char *)s;*p;++p) if(*p<32||*p==127) control=true;
    if(control) {
        if(!bw_sb_append_cstr(out,"$'")) return false;
        for(const unsigned char *p=(const unsigned char *)s;*p;++p) {
            const char *escape=NULL;
            switch(*p) {
            case '\n':escape="\\n";break;case '\r':escape="\\r";break;case '\t':escape="\\t";break;
            case '\\':escape="\\\\";break;case '\'':escape="\\'";break;
            default:break;
            }
            if(escape) {if(!bw_sb_append_cstr(out,escape)) return false;}
            else if(*p<32||*p==127) {if(!bw_sb_appendf(out,"\\%03o",(unsigned)*p)) return false;}
            else if(!bw_sb_push_char(out,(char)*p)) return false;
        }
        return bw_sb_push_char(out,'\'');
    }
    for(;*s;++s) {
        unsigned char c=(unsigned char)*s;
        if(c<128&&!isalnum(c)&&!strchr("_@%+=:,./-",c)&&!bw_sb_push_char(out,'\\')) return false;
        if(!bw_sb_push_char(out,*s)) return false;
    }
    return true;
}
static bool padded(BwStrBuf *out,const char *s,size_t len,int width,int precision,bool left)
{
    if(precision>=0&&(size_t)precision<len) len=(size_t)precision;
    size_t pad=width>0&&(size_t)width>len?(size_t)width-len:0;
    if(!bw_sb_reserve(out,len+pad)) return false;
    if(!left) for(size_t i=0;i<pad;++i) if(!bw_sb_push_char(out,' ')) return false;
    if(!bw_sb_append(out,s,len)) return false;
    if(left) for(size_t i=0;i<pad;++i) if(!bw_sb_push_char(out,' ')) return false;
    return true;
}
static intmax_t numeric(const char *s,bool *valid)
{
    intmax_t n=0;
    if(!*s) return 0;
    if(*s=='\''||*s=='"') {
        uint32_t cp=0;bw_utf8_decode(s+1,strlen(s+1),&cp);return (intmax_t)cp;
    }
    if(!integer(s,&n,0)) *valid=false;
    return n;
}
static const char *next_arg(int argc,const char *const *argv,int *i)
{
    return *i<argc?argv[(*i)++]:"";
}
static bool field_number(const char **p,int *n,int argc,const char *const *argv,int *i,bool *valid)
{
    if(**p=='*') {
        ++*p;intmax_t v=numeric(next_arg(argc,argv,i),valid);
        if(v>INT_MAX||v< -INT_MAX) return false;
        *n=(int)v;return true;
    }
    *n=0;
    while(isdigit((unsigned char)**p)) {
        int digit=**p-'0';
        if(*n>(INT_MAX-digit)/10) return false;
        *n=*n*10+digit;++*p;
    }
    return true;
}
BI(printf)
{
    int i=1;const char *var=NULL;
    if(i<argc&&eq(argv[i],"-v")) {
        if(i+1>=argc) return err(sh,argv[0],"missing variable name",2);
        var=argv[i+1];i+=2;
    }
    if(i<argc&&eq(argv[i],"--")) ++i;
    if(i==argc) return err(sh,argv[0],"missing format",2);
    const char *fmt=argv[i++];BwStrBuf out={0},format={0};bool stop=false,ok=escapes(&format,fmt,false,&stop),valid=true;
    /* 格式转义后按长度扫描，允许输出 NUL。 */
    bool format_stop=stop;stop=false;
    if(!ok) goto done;
    do {
        int before=i;size_t at=0;
        while(at<format.len&&ok&&!stop) {
            char c=format.data[at++];
            if(c!='%') {ok=bw_sb_push_char(&out,c);continue;}
            if(at<format.len&&format.data[at]=='%') {++at;ok=bw_sb_push_char(&out,'%');continue;}
            const char *p=format.data+at;char flags[8]={0};size_t nf=0;
            bool left=false;
            while(*p&&strchr("-+ #0",*p)) {
                if(*p=='-') left=true;
                if(!strchr(flags,*p)&&nf<sizeof(flags)-1) flags[nf++]=*p;
                ++p;
            }
            int width=0,precision=-1;
            if(!field_number(&p,&width,argc,argv,&i,&valid)) {ok=false;break;}
            if(width<0) {width=-width;left=true;if(!strchr(flags,'-')) flags[nf++]='-';}
            if(*p=='.') {++p;if(!field_number(&p,&precision,argc,argv,&i,&valid)) {ok=false;break;}}
            /* 避免把不可信格式直接传给 C 格式化函数。 */
            char conv=*p;
            if(!conv||!strchr("sbdiuxXocq",conv)) {ok=false;break;}
            at=(size_t)(p-format.data)+1;
            const char *arg=next_arg(argc,argv,&i);
            if(strchr("sbcq",conv)) {
                BwStrBuf decoded={0};const char *data=arg;size_t len=strlen(arg);
                if(conv=='b'||conv=='q') {
                    ok=conv=='b'?escapes(&decoded,arg,true,&stop):shell_quote(&decoded,arg);
                    data=str(&decoded);len=decoded.len;
                } else if(conv=='c'&&len) len=1;
                if(ok) ok=padded(&out,data,len,width,precision,left);
                bw_sb_destroy(&decoded);
            } else {
                intmax_t n=0;uintmax_t u=0;char spec[48];int count;
                char cconv=conv=='i'?'d':conv;
                if(cconv=='d'||*arg=='\''||*arg=='"') {n=numeric(arg,&valid);u=(uintmax_t)n;}
                else if(*arg) {
                    char *end;errno=0;u=strtoumax(arg,&end,0);
                    if(end==arg||*end||errno==ERANGE) valid=false;
                }
                if(precision>=0) count=snprintf(spec,sizeof(spec),"%%%s%d.%dj%c",flags,width,precision,cconv);
                else count=snprintf(spec,sizeof(spec),"%%%s%dj%c",flags,width,cconv);
                if(count<0||(size_t)count>=sizeof(spec)) ok=false;
                else if(cconv=='d') ok=bw_sb_appendf(&out,spec,n);
                else ok=bw_sb_appendf(&out,spec,u);
            }
        }
        if(format_stop||i==before) break;
    } while(ok&&!stop&&i<argc);
done:
    if(var) {if(ok) ok=bw_bi_assign(sh,var,str(&out));}
    else if(!write_buf(sh,1,&out)) ok=false;
    bw_sb_destroy(&out);bw_sb_destroy(&format);
    if(!ok||!valid) return err(sh,argv[0],"invalid format, number or write error",1);
    return result(0);
}
static bool ifs_space(char c,const char *ifs) {return c&&strchr(" \t\n",c)&&strchr(ifs,c);}
static bool separator(char c,bool escaped,const char *ifs) {return c&&!escaped&&strchr(ifs,c);}
BI(read)
{
    bool raw=false;int fd=0,i=1;intmax_t limit=-1;const char *array=NULL,*prompt=NULL;char delim='\n';
    for(;i<argc&&argv[i][0]=='-'&&argv[i][1];++i) {
        if(eq(argv[i],"--")) {++i;break;}
        for(const char *p=argv[i]+1;*p;++p) {
            char opt=*p;
            if(opt=='r') {raw=true;continue;}
            if(!strchr("ndpau",opt)) return err(sh,argv[0],"invalid option",2);
            const char *value=p[1]?p+1:(++i<argc?argv[i]:NULL);
            if(!value) return err(sh,argv[0],"option requires an argument",2);
            intmax_t n;
            if(opt=='n') {if(!integer(value,&limit,10)||limit<0) return result(2);}
            else if(opt=='u') {if(!integer(value,&n,10)||n<0||n>=BW_MAX_FDS) return result(1);fd=(int)n;}
            else if(opt=='d') delim=*value;
            else if(opt=='p') prompt=value;
            else array=value;
            break;
        }
    }
    BwFd *in=bw_ctx_get_fd(sh,fd);if(!in) return result(1);
    if(prompt&&bw_fd_is_tty(in)) bw_ctx_printf_fd(sh,2,"%s",prompt);
    BwStrBuf line={0},mask={0};bool success=false,escaped=false,ok=true,got_delim=false;intmax_t chars=0;unsigned continuation=0;
    while(limit<0||chars<limit||continuation) {
        char c;ptrdiff_t got=bw_fd_read(in,&c,1,NULL);
        if(got<=0) break;
        if(!raw&&!escaped&&c=='\\') {escaped=true;continue;}
        if(!escaped&&c==delim) {success=true;got_delim=true;break;}
        if(escaped&&c=='\n') {escaped=false;continue;}
        if(c) {
            ok=bw_sb_push_char(&line,c)&&bw_sb_push_char(&mask,escaped?'1':'0');
            if(!ok) break;
            unsigned char byte=(unsigned char)c;
            if(continuation&&(byte&0xc0)==0x80) --continuation;
            else {
                ++chars;
                continuation=byte>=0xc2&&byte<=0xdf?1u:byte>=0xe0&&byte<=0xef?2u:byte>=0xf0&&byte<=0xf4?3u:0u;
            }
        }
        escaped=false;
    }
    if(limit>=0&&chars>=limit) success=true;
    if(ok&&got_delim&&bw_shell_opts(sh)->igncr&&delim=='\n'&&line.len&&mask.len==line.len&&line.data[line.len-1]=='\r') {
        line.data[--line.len]=0;mask.data[--mask.len]=0;
    }
    if(ok&&!array&&i==argc) ok=bw_var_set(sh,"REPLY",str(&line));
    else if(ok) {
        const char *ifs=bw_var_get(sh,"IFS");if(!ifs) ifs=" \t\n";
        size_t ifs_len=strlen(ifs)+1;
        char *copy=malloc(ifs_len);
        if(!copy) {bw_sb_destroy(&line);bw_sb_destroy(&mask);return result(1);}
        memcpy(copy,ifs,ifs_len);ifs=copy;
        if(array) ok=ident(array)&&bw_var_array_clear(sh,array,BW_VAR_INDEXED_ARRAY);
        size_t pos=0;
        while(pos<line.len&&mask.data[pos]=='0'&&ifs_space(line.data[pos],ifs)) ++pos;
        while(ok&&(array?pos<line.len:i<argc)) {
            size_t start=pos,end=pos;
            if(!array&&i==argc-1) {
                end=line.len;
                while(end>start&&mask.data[end-1]=='0'&&ifs_space(line.data[end-1],ifs)) --end;
                pos=line.len;
            } else {
                while(end<line.len&&!separator(line.data[end],mask.data[end]=='1',ifs)) ++end;
                pos=end;
                while(pos<line.len&&mask.data[pos]=='0'&&ifs_space(line.data[pos],ifs)) ++pos;
                if(pos<line.len&&separator(line.data[pos],mask.data[pos]=='1',ifs)) ++pos;
                while(pos<line.len&&mask.data[pos]=='0'&&ifs_space(line.data[pos],ifs)) ++pos;
            }
            BwStrBuf field={0};ok=bw_sb_append(&field,str(&line)+start,end-start);
            if(ok) ok=array?bw_var_array_append(sh,array,str(&field)):bw_bi_assign(sh,argv[i++],str(&field));
            bw_sb_destroy(&field);
        }
        free(copy);
    }
    bw_sb_destroy(&line);bw_sb_destroy(&mask);
    return result(!ok||!success);
}
