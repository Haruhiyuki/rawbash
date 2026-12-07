#include "tools.h"
#include <ctype.h>

static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* 单个输入块最坏扩张至 43692 字节（每字符换行），批量写入。 */
static void base64_output(char *out, size_t *used, const char *s, size_t n, size_t width, size_t *column)
{
    for (size_t i = 0; i < n; ++i) {
        out[(*used)++] = s[i];
        if (width && ++*column == width) {
            out[(*used)++] = '\n';
            *column = 0;
        }
    }
}

int tool_base64(Tool *t, int argc, char **argv)
{
    bool decode = false, options = true;
    const char *file = NULL;
    size_t width = 76;
    for (int i = 0; i < argc; ++i) {
        const char *a = argv[i], *v = NULL;
        if (options && !strcmp(a, "--help")) return tool_help(t,
            "Usage: base64 [-d|--decode] [-w COLS|--wrap=COLS] [FILE]\n  --help  display this help and exit\n");
        if (options && !strcmp(a, "--")) { options = false; continue; }
        if (options && (!strcmp(a, "-d") || !strcmp(a, "--decode"))) { decode = true; continue; }
        if (options && !strncmp(a, "-w", 2)) v = a[2] ? a+2 : (++i < argc ? argv[i] : "");
        else if (options && !strncmp(a, "--wrap=", 7)) v = a+7;
        else if (options && a[0] == '-' && a[1]) {
            diagnostic(t, a, "invalid option", 0); return 1;
        } else {
            if (file) { diagnostic(t, a, "extra operand", 0); return 1; }
            file = a; continue;
        }
        char *end = NULL;
        errno = 0;
        uintmax_t w = strtoumax(v, &end, 10);
        if (!isdigit((unsigned char)*v) || *end || errno || w > SIZE_MAX) {
            diagnostic(t, a, "invalid option", 0); return 1;
        }
        width = (size_t)w;
    }
    if (!file) file = "-";
    BwFd *fd = input(t, file);
    if (!fd) return 1;
    unsigned char buffer[16384], group[4] = {0};
    size_t used = 0, col = 0, output_used = 0;
    char output[65536];
    bool ended = false, valid = true;
    ptrdiff_t n;
    while (valid && !t->output_failed && (n = read_input(t, fd, file, buffer, sizeof(buffer))) > 0) {
        for (size_t i = 0; i < (size_t)n && valid && !t->output_failed; ++i) {
            unsigned char c = buffer[i];
            if (decode) {
                if (isspace(c)) continue;
                const char *p = c ? strchr(alphabet, c) : NULL;
                if (ended || (!p && c != '=')) { valid = false; break; }
                group[used++] = p ? (unsigned char)(p-alphabet) : 64;
                if (used != 4) continue;
                if (group[0] == 64 || group[1] == 64 ||
                    (group[2] == 64 && (group[3] != 64 || (group[1]&15))) ||
                    (group[3] == 64 && group[2] != 64 && (group[2]&3))) { valid = false; break; }
                unsigned char bytes[] = {(unsigned char)((group[0]<<2)|(group[1]>>4)),
                    (unsigned char)((group[1]<<4)|(group[2]>>2)),
                    (unsigned char)((group[2]<<6)|group[3])};
                size_t count = group[2]==64 ? 1 : group[3]==64 ? 2 : 3;
                ended = count != 3;
                memcpy(output+output_used,bytes,count);
                output_used+=count;
                used = 0;
            } else {
                group[used++] = c;
                if (used != 3) continue;
                char chars[] = {alphabet[group[0]>>2], alphabet[((group[0]&3)<<4)|(group[1]>>4)],
                    alphabet[((group[1]&15)<<2)|(group[2]>>6)], alphabet[group[2]&63]};
                base64_output(output, &output_used, chars, 4, width, &col);
                used = 0;
            }
        }
        emit(t,output,output_used);
        output_used=0;
    }
    if (decode) {
        if (!valid || used) diagnostic(t, NULL, "invalid base64 input", 0);
    } else if (!t->failed) {
        if (used) {
            char chars[] = {alphabet[group[0]>>2],
                alphabet[((group[0]&3)<<4)|(used==2 ? group[1]>>4 : 0)],
                used==2 ? alphabet[(group[1]&15)<<2] : '=', '='};
            base64_output(output, &output_used, chars, 4, width, &col);
        }
        if (width && col) output[output_used++]='\n';
        emit(t,output,output_used);
    }
    bw_fd_release(fd);
    return t->failed;
}

typedef struct {
    uint32_t h[8];
    uint64_t total;
    unsigned char block[64];
    size_t used;
} Sha256;

static uint32_t rotate(uint32_t x, unsigned r) { return (x>>r)|(x<<(32-r)); }

static void sha_block(Sha256 *s)
{
    static const uint32_t k[] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    uint32_t w[64];
    for (size_t i = 0; i < 16; ++i) {
        const unsigned char *p = s->block+4*i;
        w[i] = ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
    }
    for (size_t i = 16; i < 64; ++i) {
        uint32_t a = w[i-15], b = w[i-2];
        w[i] = w[i-16]+(rotate(a,7)^rotate(a,18)^(a>>3))+w[i-7]+(rotate(b,17)^rotate(b,19)^(b>>10));
    }
    uint32_t a=s->h[0], b=s->h[1], c=s->h[2], d=s->h[3], e=s->h[4], f=s->h[5], g=s->h[6], h=s->h[7];
    for (size_t i = 0; i < 64; ++i) {
        uint32_t t1=h+(rotate(e,6)^rotate(e,11)^rotate(e,25))+((e&f)^(~e&g))+k[i]+w[i];
        uint32_t t2=(rotate(a,2)^rotate(a,13)^rotate(a,22))+((a&b)^(a&c)^(b&c));
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    s->h[0]+=a; s->h[1]+=b; s->h[2]+=c; s->h[3]+=d;
    s->h[4]+=e; s->h[5]+=f; s->h[6]+=g; s->h[7]+=h;
}

static void sha_update(Sha256 *s, const unsigned char *p, size_t n)
{
    s->total += n;
    while (n) {
        size_t count = sizeof(s->block)-s->used;
        if (count > n) count = n;
        memcpy(s->block+s->used,p,count);
        s->used+=count; p+=count; n-=count;
        if (s->used==64) { sha_block(s); s->used=0; }
    }
}

static bool sha_file(Tool *t, const char *name, char hex[65])
{
    BwFd *fd = input(t, name);
    if (!fd) return false;
    Sha256 s = {{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19},0,{0},0};
    unsigned char buf[16384];
    ptrdiff_t n;
    while ((n=read_input(t,fd,name,buf,sizeof(buf)))>0) sha_update(&s,buf,(size_t)n);
    bw_fd_release(fd);
    if (n<0) return false;
    uint64_t bits=s.total*8;
    unsigned char padding[64]={0x80}, length[8];
    for (size_t i=0;i<8;++i) length[7-i]=(unsigned char)(bits>>(i*8));
    sha_update(&s,padding,s.used<56 ? 56-s.used : 120-s.used);
    sha_update(&s,length,8);
    static const char digits[]="0123456789abcdef";
    for (size_t i=0;i<8;++i)
        for (size_t j=0;j<8;++j) hex[i*8+j]=digits[(s.h[i]>>(28-j*4))&15];
    hex[64]=0;
    return true;
}

static bool escaped_filename(const char *name)
{
    return strpbrk(name,"\\\n") != NULL;
}

static void emit_filename(Tool *t, const char *name)
{
    const char *start=name;
    for (; *name; ++name) {
        if (*name!='\\' && *name!='\n') continue;
        emit(t,start,(size_t)(name-start));
        say(t,*name=='\\'?"\\\\":"\\n");
        start=name+1;
    }
    say(t,start);
}

static bool check_line(Tool *t, BwStrBuf *line, bool *seen)
{
    if (line->len && line->data[line->len-1]=='\r') line->data[--line->len]=0;
    bool escaped=line->len && line->data[0]=='\\';
    size_t offset=escaped?1:0;
    const char *hash=line->data?line->data+offset:"";
    bool valid=line->len>66+offset && hash[64]==' ' && (hash[65]==' ' || hash[65]=='*') &&
        !memchr(line->data,0,line->len);
    for (size_t i=0;valid && i<64;++i) valid=isxdigit((unsigned char)hash[i])!=0;
    if (!valid) { diagnostic(t,NULL,"invalid checksum line",0); return false; }
    char *name=line->data+offset+66;
    if (escaped) {
        char *out=name;
        for (const char *p=name; *p; ++p) {
            char c=*p;
            if (c=='\\') {
                c=*++p;
                if (c=='n') c='\n';
                else if (c!='\\') { diagnostic(t,NULL,"invalid checksum line",0); return false; }
            }
            *out++=c;
        }
        *out=0;
    }
    *seen=true;
    char hex[65];
    bool ok=sha_file(t,name,hex);
    for (size_t i=0;ok && i<64;++i) ok=hex[i]==tolower((unsigned char)hash[i]);
    if (escaped_filename(name)) say(t,"\\");
    emit_filename(t,name); say(t,ok ? ": OK\n" : ": FAILED\n");
    if (!ok) t->failed=true;
    return ok;
}

static void sha_check(Tool *t, const char *name)
{
    BwFd *fd=input(t,name);
    if (!fd) return;
    BwStrBuf line={0};
    char buf[4096];
    bool seen=false, ok=true;
    ptrdiff_t n;
    while (ok && (n=read_input(t,fd,name,buf,sizeof(buf)))>0) {
        for (size_t i=0;i<(size_t)n;++i) {
            if (buf[i]=='\n') { check_line(t,&line,&seen); bw_sb_clear(&line); }
            else if (line.len>=1024*1024 || !bw_sb_push_char(&line,buf[i])) {
                diagnostic(t,name,"checksum line too long",0); ok=false; break;
            }
        }
    }
    if (ok && line.len) check_line(t,&line,&seen);
    if (!seen) diagnostic(t,name,"no valid checksum lines",0);
    bw_sb_destroy(&line); bw_fd_release(fd);
}

int tool_sha256sum(Tool *t, int argc, char **argv)
{
    bool check=false, options=true;
    int n=0;
    for (int i=0;i<argc;++i) {
        const char *a=argv[i];
        if (options && !strcmp(a,"--help")) return tool_help(t,
            "Usage: sha256sum [-c|--check] [FILE...]\n  --help  display this help and exit\n");
        if (options && !strcmp(a,"--")) options=false;
        else if (options && (!strcmp(a,"-c") || !strcmp(a,"--check"))) check=true;
        else if (options && a[0]=='-' && a[1]) { diagnostic(t,a,"invalid option",0); return 1; }
        else argv[n++]=argv[i];
    }
    for (int i=0;i<(n?n:1);++i) {
        const char *name=n?argv[i]:"-";
        if (check) sha_check(t,name);
        else {
            char hex[65];
            if (sha_file(t,name,hex)) {
                if (escaped_filename(name)) say(t,"\\");
                say(t,hex); say(t,"  "); emit_filename(t,name); say(t,"\n");
            }
        }
    }
    return t->failed;
}
