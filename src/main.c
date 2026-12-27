#include "builtins/bw_builtins.h"
#include "base/bw_utf8.h"
#include "frontend/bw_parser.h"
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <wchar.h>
#include <windows.h>
#endif
static const char *text(const BwStrBuf *s) {return s->data?s->data:"";}
static bool read_all(BwFd *fd,BwStrBuf *src)
{
    char buf[8192];if(!fd) return false;
    for(;;) {
        ptrdiff_t n=bw_fd_read(fd,buf,sizeof(buf),NULL);
        if(n<=0) return n==0;
        if(!bw_sb_append(src,buf,(size_t)n)) return false;
    }
}
static const char *alias_lookup(const char *name,size_t len,void *ud) {return bw_shell_get_alias(ud,name,len);}
/* stdin 按完整语法单元执行，不能预读并吞掉 read 命令需要的数据。 */
static bool needs_more_input(const BwParseResult *r)
{
    return r->status==BW_PARSE_INCOMPLETE ||
        ((r->status==BW_PARSE_OK || r->status==BW_PARSE_EOF) && r->trailing_continuation);
}

static int stream_script(BwShell *sh,BwFd *fd)
{
    BwStrBuf src={0};int status=0;bool first_chunk=true;
    for(;;) {
        char ch;
        ptrdiff_t n=bw_fd_read(fd,&ch,1,NULL);
        if(n<0) {status=1;break;}
        if(n>0&&!bw_sb_push_char(&src,ch)) {status=1;break;}
        if(n>0&&ch!='\n') continue;
        if(!src.len) break;
        if(first_chunk) {
            first_chunk=false;
            size_t skip=bw_utf8_bom_size(text(&src),src.len);
            if(skip) {
                memmove(src.data,src.data+skip,src.len-skip+1);
                src.len-=skip;
            }
            if(!src.len) {
                if(!n) break;
                continue;
            }
        }
        BwArena arena;bw_arena_init(&arena,4096);
        BwParseOpts opts={alias_lookup,sh,true,0};
        BwParseResult parsed=n?bw_parse_probe(&arena,text(&src),src.len,&opts):
            bw_parse_script(&arena,text(&src),src.len,&opts);
        bw_arena_destroy(&arena);
        if(n>0&&needs_more_input(&parsed)) continue;
        if(parsed.status==BW_PARSE_EOF) {
            bw_sb_clear(&src);
            if(!n) break;
            continue;
        }
        BwExecResult r=bw_shell_eval(sh,text(&src),src.len,"stdin");
        status=r.status;bw_sb_clear(&src);
        if(r.flow!=BW_FLOW_NORMAL||parsed.status==BW_PARSE_ERROR||!n) break;
    }
    bw_sb_destroy(&src);return status;
}
typedef struct {
    BwShell *sh;
    const char *prefix;
    size_t prefix_len;
    BwCompAddFn add;
    void *add_ctx;
    const char *dir;
    const char *pathext;
    const char *path;
    size_t seen;
    size_t added;
    bool ok;
} ShellCompCtx;
static bool comp_builtin_cb(const char *name, void *ud)
{
    ShellCompCtx *c = ud;
    if (strncmp(name, c->prefix, c->prefix_len)) return true;
    c->ok = c->add(name, false, c->add_ctx);
    return c->ok;
}
static bool comp_named_cb(const char *name, const char *value, void *ud)
{
    (void)value;
    return comp_builtin_cb(name, ud);
}
static bool comp_var_cb(const char *name, const BwVar *var, void *ud)
{
    (void)var;
    return comp_builtin_cb(name, ud);
}
#ifdef _WIN32
static bool comp_fs_prefix_matches(const char *name, const char *prefix, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char a = (unsigned char)name[i], b = (unsigned char)prefix[i];
        if (!a) return false;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
        if (a != b) return false;
    }
    return true;
}
static bool comp_file_executable(ShellCompCtx *c, const char *name)
{
    BwStrBuf full = {0}, exe = {0}, interp = {0}, arg = {0};
    bool ok = bw_sb_append_cstr(&full, c->dir) &&
        (!full.len || (full.data[full.len - 1] != '\\' && full.data[full.len - 1] != '/' ? bw_sb_push_char(&full, '\\') : true)) &&
        bw_sb_append_cstr(&full, name) &&
        bw_pal_find_exe(bw_shell_cwd(c->sh), full.data, NULL, "",
                        &exe, &interp, &arg, NULL) != BW_EXE_NONE;
    bw_sb_destroy(&full); bw_sb_destroy(&exe); bw_sb_destroy(&interp); bw_sb_destroy(&arg);
    return ok;
}
#endif
static bool comp_path_cmd_cb(const char *name, bool is_dir, void *ud)
{
    ShellCompCtx *c = ud;
    if (!c->ok || ++c->seen > 2048 || c->added >= 512) return false;
    if (is_dir || !strcmp(name, ".") || !strcmp(name, "..")) return true;
#ifdef _WIN32
    if (!comp_fs_prefix_matches(name, c->prefix, c->prefix_len)) return true;
    const char *dot = strrchr(name, '.');
    bool has_pathext = dot && dot != name && bw_pal_pathext_contains(c->pathext, dot);
    bool stem_resolvable = has_pathext && !memchr(name, '.', (size_t)(dot - name));
    bool exec_checked = false, is_exec = false;
    if (stem_resolvable && (size_t)(dot - name) >= c->prefix_len) {
        exec_checked = true;
        is_exec = comp_file_executable(c, name);
        if (is_exec) {
            BwStrBuf stem = {0};
            if (!bw_sb_append(&stem, name, (size_t)(dot - name))) c->ok = false;
            else {
                c->ok = c->add(stem.data, false, c->add_ctx);
                if (c->ok) ++c->added;
            }
            bw_sb_destroy(&stem);
            if (!c->ok) return false;
        }
    }
    if (!stem_resolvable || memchr(c->prefix, '.', c->prefix_len)) {
        if (!exec_checked) is_exec = comp_file_executable(c, name);
        if (is_exec) {
            c->ok = c->add(name, false, c->add_ctx);
            if (c->ok) ++c->added;
        }
    }
    return c->ok;
#else
    if (strncmp(name, c->prefix, c->prefix_len)) return true;
    BwStrBuf full = {0};
    bool exec = false;
    if (bw_sb_append_cstr(&full, c->dir) && bw_sb_push_char(&full, '/') &&
        bw_sb_append_cstr(&full, name)) {
        BwStat st;
        if (bw_pal_stat(bw_shell_cwd(c->sh), text(&full), true, &st))
            exec = !st.is_dir && st.executable;
    }
    bw_sb_destroy(&full);
    if (exec) {
        c->ok = c->add(name, false, c->add_ctx);
        if (c->ok) ++c->added;
    }
    return c->ok;
#endif
}
static void shell_complete_provider(BwCompKind kind, const char *prefix, size_t prefix_len,
                                    BwCompAddFn add, void *add_ctx, void *userdata)
{
    BwShell *sh = userdata;
    if (!sh || kind == BW_COMP_PATH) return;
    ShellCompCtx c = {sh, prefix, prefix_len, add, add_ctx, NULL, NULL, NULL, 0, 0, true};
    if (kind == BW_COMP_VAR) {
        if (prefix_len && prefix[0] == '$') {
            size_t skip = (prefix_len >= 2 && prefix[1] == '{') ? 2u : 1u;
            c.prefix = prefix + skip;
            c.prefix_len = prefix_len - skip;
        }
        bw_var_iter(sh, comp_var_cb, &c);
        return;
    }
    static const char *const keywords[] = {
        "if", "then", "else", "elif", "fi", "for", "while", "until",
        "do", "done", "case", "esac", "in", "function", "time", "select"
    };
    bw_builtins_iter(comp_builtin_cb, &c);
    for (size_t i = 0; c.ok && i < sizeof(keywords) / sizeof(keywords[0]); ++i)
        (void)comp_builtin_cb(keywords[i], &c);
    if (c.ok) bw_shell_iter_aliases(sh, comp_named_cb, &c);
    if (c.ok) bw_shell_iter_funcs(sh, comp_named_cb, &c);
    const char *path = bw_var_get(sh, "PATH");
    if (!c.ok || !path) return;
    c.pathext = bw_var_get(sh, "PATHEXT");
    c.path = path;
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    for (size_t dirs = 0; c.ok && c.added < 512 && dirs < 64; ++dirs) {
        const char *end = strchr(path, sep);
        size_t n = end ? (size_t)(end - path) : strlen(path);
        BwStrBuf dir = {0};
        if (n ? bw_sb_append(&dir, path, n) : bw_sb_append_cstr(&dir, ".")) {
            c.dir = text(&dir);
            c.seen = 0;
            (void)bw_pal_readdir(bw_shell_cwd(sh), c.dir, comp_path_cmd_cb, &c);
        }
        bw_sb_destroy(&dir);
        if (!end) break;
        path = end + 1;
    }
}
static size_t history_limit(BwShell *sh, const char *name, size_t fallback)
{
    return bw_history_parse_limit(bw_var_get(sh, name), fallback);
}

static bool history_path(BwShell *sh, const char *cwd, BwStrBuf *out)
{
    const char *file = bw_var_get(sh, "HISTFILE");
    return file && *file && bw_pal_resolve_path(cwd, file, out);
}

static bool history_default(BwShell *sh)
{
    if (bw_var_get(sh, "HISTFILE")) return true;
    const char *home = bw_var_get(sh, "HOME");
    if (!home || !*home) return true;
    BwStrBuf path = {0};
    bool ok = bw_sb_append_cstr(&path, home) && bw_sb_append_cstr(&path, "/.bash_history") &&
        bw_var_set(sh, "HISTFILE", path.data);
    bw_sb_destroy(&path);
    return ok;
}

static void terminal_cwd(BwShell *sh, BwFd *in, BwFd *out)
{
    if (!bw_fd_is_tty(in) || !bw_fd_is_tty(out) || !bw_var_get(sh, "WT_SESSION")) return;
    const char *cwd = bw_shell_cwd(sh);
    /* 控制字符不能进入终端 OSC 参数。 */
    for (size_t i = 0, len = strlen(cwd); i < len;) {
        uint32_t cp = 0;
        i += bw_utf8_decode(cwd + i, len - i, &cp);
        if (cp < 0x20 || (cp >= 0x7f && cp <= 0x9f)) return;
    }
    bw_ctx_printf_fd(sh, 2, "\033]9;9;%s\033\\", cwd);
}

static bool parse_semver3(const char *s, unsigned out[3])
{
    if (!s) return false;
    if (*s == 'v' || *s == 'V') ++s;
    for (int i = 0; i < 3; ++i) {
        if (!isdigit((unsigned char)*s)) return false;
        unsigned long v = 0;
        while (isdigit((unsigned char)*s)) {
            if (v > 999999ul) return false;
            v = v * 10ul + (unsigned long)(*s++ - '0');
        }
        out[i] = (unsigned)v;
        if (i < 2) {
            if (*s != '.') return false;
            ++s;
        }
    }
    return *s == '\0' || *s == '"' || *s == '-' || *s == '+';
}

/* 零网络、零额外 DLL：仅在交互 TTY 启动时读取本地 100 字节缓存提示新版本。 */
static void maybe_show_update_notice(BwShell *sh, BwConsole *console)
{
    BwFd *in = bw_ctx_get_fd(sh, 0), *out = bw_ctx_get_fd(sh, 2);
    if (!console || !bw_fd_is_tty(in) || !bw_fd_is_tty(out)) return;
    const char *disable = bw_var_get(sh, "RAWBASH_NO_UPDATE_CHECK");
    if (disable && (!strcmp(disable, "1") || !strcmp(disable, "true"))) return;
    const char *ci = bw_var_get(sh, "CI");
    if (ci && *ci) return;
    BwStrBuf path = {0};
    const char *override = bw_var_get(sh, "RAWBASH_UPDATE_FILE");
    bool have_path = false;
    if (override && *override) {
        have_path = bw_sb_append_cstr(&path, override);
    } else {
#ifdef _WIN32
        const char *local_app = bw_var_get(sh, "LOCALAPPDATA");
        if (local_app && *local_app)
            have_path = bw_sb_append_cstr(&path, local_app) && bw_sb_append_cstr(&path, "/rawbash/update-check.json");
#endif
        if (!have_path) {
            const char *home = bw_var_get(sh, "HOME");
            if (home && *home)
                have_path = bw_sb_append_cstr(&path, home) && bw_sb_append_cstr(&path, "/.rawbash-update");
        }
    }
    if (!have_path) { bw_sb_destroy(&path); return; }
    BwFd *fd = bw_fd_open_raw(bw_shell_cwd(sh), text(&path), BW_OPEN_READ, NULL);
    bw_sb_destroy(&path);
    if (!fd) return;
    char buf[513];
    ptrdiff_t n = bw_fd_read(fd, buf, sizeof(buf) - 1, NULL);
    bw_fd_release(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    const char *key = strstr(buf, "\"latest\"");
    if (!key) return;
    const char *colon = strchr(key + 8, ':');
    if (!colon) return;
    const char *q = strchr(colon + 1, '"');
    if (!q) return;
    unsigned cur[3] = {0}, lat[3] = {0};
    if (!parse_semver3(RAWBASH_VERSION, cur) || !parse_semver3(q + 1, lat)) return;
    bool newer = (lat[0] > cur[0]) ||
                 (lat[0] == cur[0] && lat[1] > cur[1]) ||
                 (lat[0] == cur[0] && lat[1] == cur[1] && lat[2] > cur[2]);
    if (newer) {
        bw_ctx_printf_fd(sh, 2,
            "rawbash: update available %u.%u.%u -> %u.%u.%u (run 'rawbash-upgrade', 'npx @rawbash/cli upgrade', or 'winget upgrade rawbash')\n",
            cur[0], cur[1], cur[2], lat[0], lat[1], lat[2]);
    }
}

static int interactive(BwShell *sh, BwConsole *console)
{
    BwCancelToken *cancel=bw_shell_get_cancel_token(sh);
    BwHistory *history=bw_history_create(history_limit(sh,"HISTSIZE",1000));
    BwStrBuf history_cwd={0}, history_file={0};
    if (bw_sb_append_cstr(&history_cwd,bw_shell_cwd(sh)) &&
        history_path(sh,history_cwd.data,&history_file))
        (void)bw_history_load_file(history,history_cwd.data,history_file.data);
    bw_shell_set_history(sh,history);
    BwStrBuf src={0},line={0},prompt={0};
    BwLineEditOpts le_opts={shell_complete_provider,sh,bw_shell_cwd(sh),true,
#ifdef _WIN32
        true,true
#else
        false,false
#endif
    };
    int status=0;
    maybe_show_update_notice(sh, console);
    for(;;) {
        bw_history_set_limit(history,history_limit(sh,"HISTSIZE",1000));
        bw_reap_background(sh);
        const char *user=bw_var_get(sh,"USER");if(!user) user=bw_var_get(sh,"USERNAME");
        const char *host=bw_var_get(sh,"HOSTNAME");if(!host) host=bw_var_get(sh,"COMPUTERNAME");
        const char *ps=bw_var_get(sh,src.len?"PS2":"PS1");
        if(!ps) ps=src.len?"> ":((user&&*user&&host&&*host)?"\\u@\\h:\\w\\$ ":"\\w\\$ ");
        BwPromptCtx pc={bw_shell_pwd(sh),user,host,status,bw_var_get(sh,"HOME")};
        if(!bw_prompt_render(ps,&pc,&prompt)) {status=1;break;}
        le_opts.cwd=bw_shell_cwd(sh);
        if(console) bw_console_enter_edit(console);
        BwFd *in=bw_ctx_get_fd(sh,0),*out=bw_ctx_get_fd(sh,2);
        terminal_cwd(sh,in,out);
        if(!console||!bw_fd_is_tty(in)) bw_ctx_write_fd(sh,2,text(&prompt),prompt.len);
        BwLineStatus ls=bw_lineedit_read_ex(console,in,out,text(&prompt),history,cancel,&le_opts,&line);
        if(ls==BW_LINE_INTERRUPTED) {
            bw_cancel_reset(cancel);bw_sb_clear(&src);status=130;bw_shell_set_last_status(sh,status);
            bw_ctx_write_fd(sh,2,"\n",1);continue;
        }
        if(ls==BW_LINE_ERROR) {status=1;break;}
        bool eof=ls==BW_LINE_EOF;
        if(eof && !src.len) {
            if(console&&bw_fd_is_tty(in)&&bw_fd_is_tty(out)) bw_ctx_write_fd(sh,2,"exit\n",5);
            break;
        }
        if(!eof && (!bw_sb_append(&src,text(&line),line.len)||!bw_sb_push_char(&src,'\n'))) {status=1;break;}
        BwArena arena;bw_arena_init(&arena,4096);
        BwParseOpts opts={alias_lookup,sh,true,0};
        BwParseResult parsed=eof?bw_parse_script(&arena,text(&src),src.len,&opts):
            bw_parse_probe(&arena,text(&src),src.len,&opts);
        bw_arena_destroy(&arena);
        if(!eof && needs_more_input(&parsed)) continue;
        if(parsed.status==BW_PARSE_EOF) {
            if(history&&src.len) bw_history_add(history,text(&src),src.len-1);
            bw_sb_clear(&src);
            if(eof) break;
            continue;
        }
        if(eof && parsed.status!=BW_PARSE_OK) {
            bw_ctx_printf_fd(sh,2,"bash: syntax error: unexpected end of file\n");status=2;break;
        }
        if(history&&src.len) bw_history_add(history,text(&src),src.len-1);
        if(console) bw_console_enter_foreground(console);
        BwExecResult r=bw_shell_eval(sh,text(&src),src.len,"bash");
        status=r.status;bw_sb_clear(&src);
        if(eof || r.flow==BW_FLOW_EXIT_SHELL) break;
        if(r.flow==BW_FLOW_CANCELLED) bw_cancel_reset(cancel);
    }
    if(console) bw_console_enter_foreground(console);
    bw_shell_set_last_status(sh,status);
    bw_shell_run_exit_trap(sh);
    status=bw_shell_last_status(sh);
    bw_history_set_limit(history,history_limit(sh,"HISTSIZE",1000));
    bw_sb_clear(&history_file);
    if (history_cwd.len && history_path(sh,history_cwd.data,&history_file))
        (void)bw_history_save_file(history,history_cwd.data,history_file.data,
                                  history_limit(sh,"HISTFILESIZE",2000));
    bw_sb_destroy(&history_cwd);bw_sb_destroy(&history_file);
    bw_shell_set_history(sh,NULL);bw_history_destroy(history);
    bw_sb_destroy(&src);bw_sb_destroy(&line);bw_sb_destroy(&prompt);return status;
}
/* 登录 shell 优先读取用户的第一份登录配置；交互非登录 shell 读取 .bashrc。 */
static BwExecResult startup(BwShell *sh,bool login,bool norc,bool noprofile)
{
    BwExecResult r={BW_FLOW_NORMAL,0,0};
    if(login?noprofile:(!bw_shell_opts(sh)->interactive||norc)) return r;
    const char *home=bw_var_get(sh,"HOME");
    if(!home||!*home) return r;
    const char *const profiles[]={".bash_profile",".bash_login",".profile",".bashrc"};
    for(size_t i=login?0:3;i<(login?3u:4u);++i) {
        BwStrBuf path={0},src={0};
        if(!bw_sb_append_cstr(&path,home)||!bw_sb_push_char(&path,'/')||!bw_sb_append_cstr(&path,profiles[i])) {
            bw_sb_destroy(&path);return (BwExecResult){BW_FLOW_NORMAL,1,0};
        }
        BwFd *fd=bw_fd_open(bw_shell_cwd(sh),text(&path),BW_OPEN_READ,NULL);
        bool opened=fd!=NULL;
        if(opened) {
            if(read_all(fd,&src)) {
                size_t skip=bw_utf8_bom_size(text(&src),src.len);
                r=bw_shell_eval(sh,text(&src)+skip,src.len-skip,text(&path));
            }
            else r.status=1;
            bw_fd_release(fd);
        }
        bw_sb_destroy(&src);bw_sb_destroy(&path);
        if(opened) break;
    }
    return r;
}
typedef enum {
    TOOLS_UNSPECIFIED, TOOLS_OFF, TOOLS_PREPEND, TOOLS_BEFORE_SYSTEM32
} ToolsPrecedence;

static ToolsPrecedence tools_mode(const char *value)
{
    if (!value) return TOOLS_UNSPECIFIED;
    if (!strcmp(value, "off")) return TOOLS_OFF;
    if (!strcmp(value, "prepend")) return TOOLS_PREPEND;
    if (!strcmp(value, "before-system32")) return TOOLS_BEFORE_SYSTEM32;
    return TOOLS_UNSPECIFIED;
}

static bool path_slash(char c)
{
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

/* 只规范化比较视图，保留 PATH 中其他项的原始拼写和空项。 */
static BwSlice path_entry(const char *p, size_t n)
{
#ifdef _WIN32
    if (n >= 2 && p[0] == '"' && p[n-1] == '"') { ++p; n -= 2; }
#endif
    while (n > 1 && path_slash(p[n-1])) {
#ifdef _WIN32
        if (n == 3 && p[1] == ':') break;
#endif
        --n;
    }
    return (BwSlice){p, n};
}

static bool path_entry_matches(const char *p, size_t n, const char *other)
{
    if (!other || !*other || !n) return false;
    BwSlice a = path_entry(p, n), b = path_entry(other, strlen(other));
#ifdef _WIN32
    uint16_t *wa = NULL, *wb = NULL;
    size_t na = 0, nb = 0;
    bool equal = false;
    if (a.len && b.len && bw_utf8_to_utf16(a.data, a.len, &wa, &na) &&
        bw_utf8_to_utf16(b.data, b.len, &wb, &nb)) {
        for (size_t i = 0; i < na; ++i) if (wa[i] == '/') wa[i] = '\\';
        for (size_t i = 0; i < nb; ++i) if (wb[i] == '/') wb[i] = '\\';
        equal = CompareStringOrdinal((const wchar_t *)wa, -1, (const wchar_t *)wb, -1, TRUE) == CSTR_EQUAL;
    }
    free(wa);
    free(wb);
    return equal;
#else
    return a.len == b.len && !memcmp(a.data, b.data, a.len);
#endif
}

#ifdef _WIN32
typedef struct {
    const char *systemroot;
    const char *windir;
} ToolsSystemRoot;

static bool tools_root_var(const char *name, const BwVar *var, void *ud)
{
    ToolsSystemRoot *root = ud;
    size_t n = strlen(name);
    if (n == 10 && comp_fs_prefix_matches(name, "SystemRoot", n))
        root->systemroot = bw_var_value(var);
    else if (n == 6 && comp_fs_prefix_matches(name, "WINDIR", n))
        root->windir = bw_var_value(var);
    return true;
}
#endif

static bool tools_is_system_dir(const char *entry, size_t n, const char *sysdir)
{
#ifdef _WIN32
    if (path_entry_matches(entry, n, "%SystemRoot%\\System32") ||
        path_entry_matches(entry, n, "%WINDIR%\\System32")) return true;
#endif
    return path_entry_matches(entry, n, sysdir);
}

static bool tools_directory(BwShell *sh, BwStrBuf *dir)
{
    const char *cwd = bw_shell_cwd(sh);
    const char *override = bw_var_get(sh, "RAWBASH_TOOLS_DIR");
    BwStat st = {0};
    if (override && *override && bw_pal_stat(cwd, override, true, &st) && st.is_dir)
        return bw_pal_resolve_path(cwd, override, dir);

    BwStrBuf exe = {0};
    bool ok = false;
    if (bw_pal_self_exe(&exe)) {
        size_t n = exe.len;
        while (n && !path_slash(exe.data[n-1])) --n;
        if (n) {
            exe.len = n;
            exe.data[n] = '\0';
            ok = bw_sb_append_cstr(&exe, "../tools") &&
                bw_pal_resolve_path(cwd, exe.data, dir) &&
                bw_pal_stat(cwd, dir->data, true, &st) && st.is_dir;
#ifdef _WIN32
            if(ok) ok = (bw_pal_stat(dir->data, "find.exe", true, &st) && st.is_regular) ||
                         (bw_pal_stat(dir->data, "sort.exe", true, &st) && st.is_regular);
#endif
        }
    }
    bw_sb_destroy(&exe);
    return ok;
}

static bool append_path_entry(BwStrBuf *path, bool *emitted, char sep, const char *p, size_t n)
{
    if ((*emitted && !bw_sb_push_char(path, sep)) || !bw_sb_append(path, p, n)) return false;
    *emitted = true;
    return true;
}

static void apply_tools_precedence(BwShell *sh, ToolsPrecedence mode)
{
    if (mode != TOOLS_PREPEND && mode != TOOLS_BEFORE_SYSTEM32) return;
    const char *path = bw_var_get(sh, "PATH");
    if (!path || !*path) return;
    BwStrBuf dir = {0}, sys = {0}, result = {0};
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    if (!tools_directory(sh, &dir) || strchr(dir.data, sep)) goto done;
    const char *sysdir = NULL;
    if (mode == TOOLS_BEFORE_SYSTEM32) {
#ifdef _WIN32
        ToolsSystemRoot root = {0};
        bw_var_iter(sh, tools_root_var, &root);
        const char *base = root.systemroot && *root.systemroot ? root.systemroot :
            root.windir && *root.windir ? root.windir : "C:\\Windows";
        BwSlice normalized = path_entry(base, strlen(base));
        if (!bw_sb_append(&sys, normalized.data, normalized.len) ||
            ((!sys.len || !path_slash(sys.data[sys.len-1])) && !bw_sb_push_char(&sys, '\\')) ||
            !bw_sb_append_cstr(&sys, "System32")) goto done;
        sysdir = sys.data;
#else
        sysdir = bw_var_get(sh, "RAWBASH_TEST_SYSDIR");
#endif
        if (tools_is_system_dir(dir.data, dir.len, sysdir)) goto done;
    }
    bool emitted = false, inserted = false;
    if (mode == TOOLS_PREPEND) {
        if (!append_path_entry(&result, &emitted, sep, dir.data, dir.len)) goto done;
        inserted = true;
    }
    for (const char *p = path;;) {
        const char *end = strchr(p, sep);
        size_t n = end ? (size_t)(end-p) : strlen(p);
        if (!path_entry_matches(p, n, dir.data)) {
            if (!inserted && tools_is_system_dir(p, n, sysdir)) {
                if (!append_path_entry(&result, &emitted, sep, dir.data, dir.len)) goto done;
                inserted = true;
            }
            if (!append_path_entry(&result, &emitted, sep, p, n)) goto done;
        }
        if (!end) break;
        p = end + 1;
    }
    if (!inserted && !append_path_entry(&result, &emitted, sep, dir.data, dir.len)) goto done;
    (void)bw_var_set(sh, "PATH", result.data);
done:
    bw_sb_destroy(&dir);
    bw_sb_destroy(&sys);
    bw_sb_destroy(&result);
}

static int bw_main_utf8(int argc,char **argv)
{
    BwShell *sh=bw_shell_create();if(!sh) return 1;
    BwConsole *console=bw_console_init(bw_shell_get_cancel_token(sh));
    bw_shell_set_builtin_lookup(sh,bw_builtins_lookup);
    const char *cmd=NULL,*file=NULL;bool stdin_mode=false,login=false,norc=false,noprofile=false;int i=1,status=0;
    bool launch = false, script_option = false;
    const char *cwd = NULL, *log = NULL;
    ToolsPrecedence precedence = TOOLS_UNSPECIFIED;
    for(;i<argc;++i) {
        const char *p=argv[i];
        if(!strcmp(p,"--")) {++i;break;}
        if (!strcmp(p, "--launch")) {
            if (launch || script_option) goto invalid_launch;
            launch = true;
            continue;
        }
        if (launch && (!strcmp(p, "--cwd") || !strncmp(p, "--cwd=", 6) ||
                       !strcmp(p, "--log") || !strncmp(p, "--log=", 6))) {
            const char **value = p[2] == 'c' ? &cwd : &log;
            if (p[5]) *value = p + 6;
            else if (++i < argc) *value = argv[i];
            else goto invalid_launch;
            continue;
        }
        if (launch && strncmp(p, "--tools", 7)) {
            if (*p == '-' || (*p == '+' && p[1])) goto invalid_launch;
            break;
        }
        if(!strcmp(p,"--version")) {bw_ctx_printf_fd(sh,1,"GNU bash, version 5.2 (rawbash " RAWBASH_VERSION ")\n");goto done;}
        if(!strcmp(p,"--help")) {
            bw_ctx_printf_fd(sh,1,
                "GNU bash, version 5.2 (rawbash " RAWBASH_VERSION ")\n"
                "Usage:\tbash [option ...] [script-file [arg ...]]\n"
                "\tbash [option ...] -c command_string [command_name [arg ...]]\n"
                "\trawbash --launch [--cwd DIR] [--log FILE] [--] PROGRAM [ARG ...]\n"
                "\tStart independently and print PID. Outer Windows jobs still apply.\n"
                "Options:\n"
                "\t-e -u -x -f -C -i -s -l -o option +o option\n"
                "\t--login --norc --noprofile --version --help --\n"
                "\t--tools-first --tools=MODE (before-system32, prepend, off)\n"
                "\tWindows default: before-system32 (disable with --tools=off)\n"
                "Type `help' to see available shell builtins.\n");
            goto done;
        }
        if (!strcmp(p, "--tools-first")) { precedence = TOOLS_BEFORE_SYSTEM32; continue; }
        if (!strncmp(p, "--tools=", 8)) {
            precedence = tools_mode(p + 8);
            if (precedence == TOOLS_UNSPECIFIED) {
                bw_ctx_printf_fd(sh, 2, "bash: invalid --tools mode: %s\n", p + 8);
                status = 2;
                goto done;
            }
            continue;
        }
        if (launch) goto invalid_launch;
        script_option = true;
        if(!strcmp(p,"--login")) {login=true;continue;}
        if(!strcmp(p,"--norc")) {norc=true;continue;}
        if(!strcmp(p,"--noprofile")) {noprofile=true;continue;}
        if((*p!='-'&&*p!='+')||!p[1]) break;
        bool enable=*p++=='-';
        for(;*p;++p) {
            if(*p=='c'&&enable) {
                /* -c 的命令串位于全部选项之后；剩余短选项继续处理。 */
                cmd="";continue;
            }
            if(*p=='s'&&enable) {stdin_mode=true;continue;}
            if(*p=='l'&&enable) {login=true;continue;}
            if(*p=='o') {
                const char *name=p[1]?p+1:(i+1<argc?argv[++i]:NULL);
                if(!name||!bw_builtin_set_option(sh,name,enable)) goto invalid;
                break;
            }
            if(!bw_builtin_set_short(sh,*p,enable)) goto invalid;
        }
    }
    if (launch) {
        if (i == argc || !*argv[i]) goto invalid_launch;
    } else if(cmd) {
        if(i==argc) goto invalid;
        cmd=argv[i++];
    } else if(!stdin_mode&&i<argc) file=argv[i++];
    const char *arg0=file?file:cmd&&i<argc?argv[i++]:argv[0];
    bw_shell_set_args(sh,arg0,(const char *const *)(argv+i),(size_t)(argc-i));
    if (precedence == TOOLS_UNSPECIFIED)
        precedence = tools_mode(bw_var_get(sh, "RAWBASH_TOOLS_PRECEDENCE"));
#ifdef _WIN32
    if (precedence == TOOLS_UNSPECIFIED) precedence = TOOLS_BEFORE_SYSTEM32;
#endif
    apply_tools_precedence(sh, precedence);
    if (launch) {
        uint32_t pid = 0;
        status = bw_shell_launch_detached(sh, cwd, log, (const char *const *)(argv + i),
                                          (size_t)(argc - i), &pid);
        goto done;
    }
    bool interactive_loop=!cmd&&!file&&(bw_shell_opts(sh)->interactive||
        (bw_fd_is_tty(bw_ctx_get_fd(sh,0))&&bw_fd_is_tty(bw_ctx_get_fd(sh,2))));
    if(interactive_loop) bw_shell_opts(sh)->interactive=true;
    if(bw_shell_opts(sh)->interactive && !history_default(sh)) {status=1;goto done;}
    BwExecResult init=startup(sh,login,norc,noprofile);
    if(init.flow==BW_FLOW_EXIT_SHELL) {status=init.status;goto exit_trap;}
    if(interactive_loop) {status=interactive(sh,console);goto done;}
    if(cmd) {
        size_t cmd_len=strlen(cmd),skip=bw_utf8_bom_size(cmd,cmd_len);
        BwExecResult r=bw_shell_eval(sh,cmd+skip,cmd_len-skip,"-c");status=r.status;
    } else {
        BwStrBuf src={0};int open_err=0;
        BwFd *fd=file?bw_fd_open(bw_shell_cwd(sh),file,BW_OPEN_READ,&open_err):bw_fd_retain(bw_ctx_get_fd(sh,0));
        if(!fd) {
            const char *msg=open_err==EACCES?"Permission denied":open_err==EISDIR?"Is a directory":"No such file or directory";
            bw_ctx_printf_fd(sh,2,"bash: %s: %s\n",file?file:"stdin",msg);
            status=(open_err==EACCES||open_err==EISDIR)?126:127;
        }
        else if(!file) status=stream_script(sh,fd);
        else if(!read_all(fd,&src)) {bw_ctx_printf_fd(sh,2,"bash: %s: cannot read script\n",file?file:"stdin");status=1;}
        else {
            size_t skip=bw_utf8_bom_size(text(&src),src.len);
            BwExecResult r=bw_shell_eval(sh,text(&src)+skip,src.len-skip,file?file:"stdin");
            status=r.status;
        }
        bw_fd_release(fd);bw_sb_destroy(&src);
    }
exit_trap:
    bw_shell_set_last_status(sh,status);bw_shell_run_exit_trap(sh);
    status=bw_shell_last_status(sh);goto done;
invalid_launch:
    bw_ctx_printf_fd(sh, 2, "bash: --launch requires PROGRAM and accepts no shell options\n"
                     "usage: rawbash --launch [--cwd DIR] [--log FILE] [--] PROGRAM [ARG ...]\n");
    status = 2;
    goto done;
invalid:
    bw_ctx_printf_fd(sh,2,"bash: invalid option or missing option argument\n");status=2;
done:
    bw_console_destroy(console);
    bw_shell_destroy(sh);return status;
}
#ifdef _WIN32
int wmain(int argc,wchar_t **wargv)
{
    char **argv=calloc((size_t)argc+1,sizeof(*argv));if(!argv) return 1;
    int status=1;
    for(int i=0;i<argc;++i) {
        BwStrBuf arg={0};
        if(!bw_utf16_to_utf8((const uint16_t *)wargv[i],wcslen(wargv[i]),&arg)||!bw_sb_reserve(&arg,0)) {
            bw_sb_destroy(&arg);goto done;
        }
        argv[i]=bw_sb_detach(&arg,NULL);
    }
    status=bw_main_utf8(argc,argv);
done:
    for(int i=0;i<argc;++i) free(argv[i]);
    free(argv);return status;
}
#else
int main(int argc,char **argv) {return bw_main_utf8(argc,argv);}
#endif
