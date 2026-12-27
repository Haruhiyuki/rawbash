#include "runtime/bw_internal.h"
#include "frontend/bw_parser.h"
#include <errno.h>
#include <ctype.h>
#include "builtins/bw_builtin_table.h"
#include <stdio.h>
#include <limits.h>

enum { BW_MAX_EXEC_DEPTH = 64, BW_MAX_NODE_DEPTH = 256 };

static BwExecResult depth_error(BwShell *sh)
{
    bw_ctx_printf_fd(sh, 2, "maximum execution depth exceeded\n");
    sh->depth_exceeded = true;
    return (BwExecResult){BW_FLOW_EXIT_SHELL, 1, 0};
}

static const char *env_override(BwShell *sh, const char *name, const BwEnvKV *extra, size_t n, char **owned)
{
    for (size_t i = n; i > 0; --i) {
        const BwEnvKV *v = &extra[i-1];
        if (v->name_len == strlen(name) && !memcmp(v->name, name, v->name_len)) {
            *owned = bw_dup(v->value, v->value_len); return *owned;
        }
    }
    return bw_var_get(sh, name);
}
/* PAL 的 NULL 流意为使用宿主标准流，而不是关闭。以断开的管道
 * 显式表示关闭的虚拟标准流，防止外部进程意外继承宿主流。 */
static BwFd *closed_stream(int fd)
{
    BwFd *r = NULL, *w = NULL;
    if (!bw_fd_pipe(&r, &w, NULL)) return NULL;
    if (fd == 0) { bw_fd_release(w); return r; }
    bw_fd_release(r); return w;
}
/* 限制候选长度与目录枚举数量，不调用外部程序。 */
enum { SPELL_LEN = 256, SPELL_COUNT = 3, SPELL_DIR_LIMIT = 512 };
typedef struct {
    const char *word, *cwd, *dir, *ext, *path;
    BwCancelToken *cancel;
    char names[SPELL_COUNT][SPELL_LEN];
    unsigned scores[SPELL_COUNT];
    size_t seen, count;
} Spell;
static unsigned edit_distance(const char *a, const char *b)
{
    size_t na=strlen(a), nb=strlen(b);
    unsigned row[SPELL_LEN];
    if (na>=SPELL_LEN || nb>=SPELL_LEN || na>nb+2 || nb>na+2) return 3;
    for (size_t j=0; j<=nb; ++j) row[j]=(unsigned)j;
    for (size_t i=1; i<=na; ++i) {
        unsigned diagonal=row[0]; row[0]=(unsigned)i;
        unsigned row_min=row[0];
        for (size_t j=1; j<=nb; ++j) {
            unsigned old=row[j], score=diagonal+(a[i-1]!=b[j-1]);
            if (row[j-1]+1<score) score=row[j-1]+1;
            if (old+1<score) score=old+1;
            row[j]=score; diagonal=old;
            if (score<row_min) row_min=score;
        }
        if (row_min>2) return 3;
    }
    return row[nb];
}
static void spell_add(Spell *s, const char *name)
{
    for (const unsigned char *p=(const unsigned char *)name; *p; ++p)
        if (*p<32 || *p==127) return;
    unsigned score=edit_distance(s->word,name);
    if (!score || score>2) return;
    size_t pos=0;
    for (;pos<s->count;++pos) {
        if (!strcmp(name,s->names[pos])) return;
        if (score<s->scores[pos]) break;
    }
    if (pos==SPELL_COUNT) return;
    if (s->count<SPELL_COUNT) ++s->count;
    for (size_t j=s->count-1;j>pos;--j) {
        memcpy(s->names[j],s->names[j-1],SPELL_LEN);
        s->scores[j]=s->scores[j-1];
    }
    strcpy(s->names[pos],name);
    s->scores[pos]=score;
}
static bool spell_named(const char *name, const char *value, void *ud)
{
    (void)value; spell_add(ud,name); return true;
}
static bool spell_file(const char *name, bool is_dir, void *ud)
{
    Spell *s=ud;
    if (++s->seen>SPELL_DIR_LIMIT || bw_cancel_is_set(s->cancel)) return false;
    if (is_dir || strlen(name)>=SPELL_LEN) return true;
    char stem[SPELL_LEN];
    strcpy(stem,name);
#ifdef _WIN32
    char *dot=strrchr(stem,'.');
    if (dot && dot != stem && bw_pal_pathext_contains(s->ext,dot)) *dot=0;
#endif
    bool same=!strcmp(stem,name);
    if (edit_distance(s->word,stem)<=2 || (!same && edit_distance(s->word,name)<=2)) {
        BwStrBuf full={0}, exe={0}, interp={0}, arg={0};
        if (bw_sb_append_cstr(&full,s->dir) && bw_sb_push_char(&full,'/') &&
            bw_sb_append_cstr(&full,name) &&
            bw_pal_find_exe(s->cwd,full.data,NULL,s->ext,&exe,&interp,&arg,NULL)!=BW_EXE_NONE) {
#ifdef _WIN32
            if (bw_pal_find_exe(s->cwd,stem,s->path,s->ext,&exe,&interp,&arg,NULL)!=BW_EXE_NONE)
                spell_add(s,stem);
            if (!same && bw_pal_find_exe(s->cwd,name,s->path,s->ext,&exe,&interp,&arg,NULL)!=BW_EXE_NONE)
                spell_add(s,name);
#else
            spell_add(s,stem);
            if (!same) spell_add(s,name);
#endif
        }
        bw_sb_destroy(&full); bw_sb_destroy(&exe); bw_sb_destroy(&interp); bw_sb_destroy(&arg);
    }
    return true;
}
static void suggest_command(BwShell *sh, const char *word, const char *path, const char *ext)
{
    if (!*word || strlen(word)>=SPELL_LEN || strpbrk(word,"/\\:")) return;
    Spell s={.word=word,.cwd=sh->cwd,.ext=ext,.path=path,.cancel=bw_shell_get_cancel_token(sh)};
#define SPELL_BUILTIN(name, fn, usage, summary, details) if (bw_shell_lookup_builtin(sh,name)) spell_add(&s,name);
    BW_BUILTIN_TABLE(SPELL_BUILTIN)
#undef SPELL_BUILTIN
    bw_shell_iter_aliases(sh,spell_named,&s);
    bw_shell_iter_funcs(sh,spell_named,&s);
    if (path) {
#ifdef _WIN32
        const char sep=';';
#else
        const char sep=':';
#endif
        /* 每个 PATH 目录至多扫描 512 项；目录数量也设一个上限。 */
        for (size_t i=0;i<64;++i) {
            const char *end=strchr(path,sep);
            size_t n=end?(size_t)(end-path):strlen(path);
            BwStrBuf dir={0};
            if (n?bw_sb_append(&dir,path,n):bw_sb_append_cstr(&dir,".")) {
                s.dir=dir.data; s.seen=0;
                bw_pal_readdir(sh->cwd,s.dir,spell_file,&s);
            }
            bw_sb_destroy(&dir);
            if (!end) break;
            path=end+1;
        }
    }
    if (s.count) {
        bw_ctx_printf_fd(sh,2,"Did you mean: ");
        for (size_t i=0;i<s.count;++i) bw_ctx_printf_fd(sh,2,"%s%s",i?", ":"",s.names[i]);
        bw_ctx_printf_fd(sh,2,"?\n");
    }
}
typedef struct {
    const char *cwd;
    BwFd *input, *output;
    uint32_t *pid;
    BwLaunchPublishFn publish;
    void *publish_ctx;
} Launch;

static bool publish_launch_pid(uint32_t pid, void *ud)
{
    BwShell *sh = ud;
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%lu\n", (unsigned long)pid);
    return len > 0 && (size_t)len < sizeof(buf) &&
        bw_ctx_write_fd(sh, 1, buf, (size_t)len) == (ptrdiff_t)len;
}

static BwExecResult spawn_external(BwShell *sh, const char *exe_path, const char *const *argv,
                                   size_t argc, const BwEnvKV *extra, size_t n, BwExeKind kind, const Launch *launch)
{
    BwExecResult r = bw_result(126);
    int err = 0;
    BwEnvKV *env = NULL; size_t count = 0;
    if (bw_var_iter_exports(sh, extra, n, &env, &count)) {
        if (launch) {
            BwSpawnOpts opts = {exe_path, argv, argc, launch->cwd, env, count,
                                launch->input, launch->output, launch->output, NULL, kind == BW_EXE_BATCH};
            bool unsafe = false;
            bool started = bw_pal_launch_detached(&opts, launch->publish, launch->publish_ctx,
                                                  launch->pid, &err, &unsafe);
            free(env);
            if (started) return bw_result(0);
            bw_ctx_printf_fd(sh, 2, "bash: --launch: %s: %s\n", argv[0], unsafe ?
                "unsafe batch argument or path for cmd.exe" : strerror(err ? err : EIO));
            return bw_result(unsafe || err == EACCES || err == EPERM || err == EISDIR || err == ENOEXEC ?
                             126 : err == ENOENT ? 127 : 1);
        }
        BwFd *streams[3] = {0}; bool ok = true;
        for (int i = 0; i < 3; ++i) {
            streams[i] = sh->fds[i] ? bw_fd_retain(sh->fds[i]) : closed_stream(i);
            if (!streams[i]) ok = false;
        }
        BwSpawnOpts opts = {exe_path, argv, argc, sh->cwd, env, count,
                            streams[0], streams[1], streams[2], sh->job, kind == BW_EXE_BATCH};
        bool unsafe_batch = false;
#ifdef _WIN32
        BwProc *proc = ok ? bw_pal_spawn_with_reason(&opts, &err, &unsafe_batch) : NULL;
#else
        BwProc *proc = ok ? bw_pal_spawn(&opts, &err) : NULL;
#endif
        for (int i = 0; i < 3; ++i) bw_fd_release(streams[i]);
        free(env);
        if (proc) {
            bw_bg_proc_start(sh, proc);
            int status = 0;
            if (bw_pal_wait(proc, sh->cancel, &status, &err)) r = bw_result(status);
            else if (bw_cancel_is_set(sh->cancel)) r = (BwExecResult){BW_FLOW_CANCELLED, 130, 0};
            bw_bg_proc_done(sh, proc);
            bw_pal_proc_destroy(proc);
        } else bw_ctx_printf_fd(sh, 2, "bash: %s: %s\n", argv[0], unsafe_batch ?
            "batch path or argument contains characters unsafe for cmd.exe" : strerror(err?err:EIO));
    } else if (launch) {
        bw_ctx_printf_fd(sh, 2, "bash: --launch: cannot export environment\n");
        return bw_result(1);
    }
    return r;
}
#ifdef _WIN32
static bool shell_interpreter(const char *name)
{
    return !strcmp(name, "/bin/sh") || !strcmp(name, "/usr/bin/sh") ||
        !strcmp(name, "/bin/bash") || !strcmp(name, "/usr/bin/bash");
}
static bool env_utility(const char *name)
{
    if (!name || !*name || *name == '-' || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p <= 0x20 || *p == 0x7f) return false;
        if (*p == '/' || *p == '\\' || *p == ':' || *p == '=' || *p == '"' || *p == '\'')
            return false;
    }
    return true;
}
#endif
static BwExecResult external(BwShell *sh, const char *const *argv, size_t argc,
                             const BwEnvKV *extra, size_t n, unsigned depth, const Launch *launch)
{
    if (!argc) return bw_result(0);
    if (depth > 8) {
        bw_ctx_printf_fd(sh, 2, "bash: %s: shebang recursion limit exceeded\n", argv[0]);
        return bw_result(126);
    }
    char *path_owned = NULL, *ext_owned = NULL;
    const char *path = env_override(sh, "PATH", extra, n, &path_owned);
    const char *ext = env_override(sh, "PATHEXT", extra, n, &ext_owned);
    BwStrBuf exe = {0}, interp = {0}, arg = {0}; int err = 0;
    const char *cwd = launch ? launch->cwd : sh->cwd;
    BwExeKind kind = bw_pal_find_exe(cwd, argv[0], path, ext, &exe, &interp, &arg, &err);
    BwExecResult r = bw_result(126);
    if (kind == BW_EXE_NONE) {
        r.status = err == ENOENT && depth == 0 ? 127 : 126;
        if (launch && err != ENOENT && err != EACCES && err != EISDIR &&
            err != ENOEXEC && err != EPERM && err != ENOTDIR) r.status = 1;
        bool explicit_path=strpbrk(argv[0],"/\\:")!=NULL;
        BwStat st;
        const char *message=r.status==127 && !explicit_path ? "command not found" : strerror(err?err:EACCES);
        if (depth && err == ENOENT) message = "shebang interpreter not found";
        if (explicit_path && r.status==126 && bw_pal_stat(cwd,argv[0],true,&st) && st.is_dir)
            message="Is a directory";
        bw_ctx_printf_fd(sh,2,"bash: %s: %s\n",argv[0],message);
        if (r.status==127 && sh->opts.interactive && !sh->subshell_depth && depth==0) suggest_command(sh,argv[0],path,ext);
    } else if (kind == BW_EXE_SHEBANG) {
        if (depth == 8) {
            bw_ctx_printf_fd(sh, 2, "bash: %s: shebang recursion limit exceeded\n", argv[0]);
        } else {
            const char *program = bw_text(&interp), *optional = bw_text(&arg);
#ifdef _WIN32
            bool self = shell_interpreter(program);
            BwStrBuf self_exe = {0};
            if (!strcmp(program, "/usr/bin/env") || !strcmp(program, "/bin/env")) {
                if (!env_utility(optional)) {
                    bw_ctx_printf_fd(sh, 2, "bash: %s: %s in shebang only supports a single program name\n", argv[0], program);
                    goto shebang_done;
                }
                program = optional;
                optional = "";
                self = !strcmp(program, "sh") || !strcmp(program, "bash");
            }
            if (self) {
                if (!bw_pal_self_exe(&self_exe)) {
                    bw_ctx_printf_fd(sh, 2, "bash: %s: cannot resolve shell interpreter\n", argv[0]);
                    goto shebang_done;
                }
                program = self_exe.data;
            }
#endif
            const char **args = calloc(argc + 3, sizeof(*args));
            if (args) {
                size_t i = 0;
                args[i++] = program;
                if (*optional) args[i++] = optional;
                args[i++] = exe.data;
                for (size_t j = 1; j < argc; ++j) args[i++] = argv[j];
#ifdef _WIN32
                if (self) r = spawn_external(sh, program, args, i, extra, n, BW_EXE_NATIVE, launch);
                else
#endif
                    r = external(sh, args, i, extra, n, depth + 1, launch);
                free(args);
            }
#ifdef _WIN32
shebang_done:
            bw_sb_destroy(&self_exe);
#endif
        }
    } else {
        r = spawn_external(sh, exe.data, argv, argc, extra, n, kind, launch);
    }
    free(path_owned); free(ext_owned);
    bw_sb_destroy(&exe); bw_sb_destroy(&interp); bw_sb_destroy(&arg); return r;
}
BwExecResult bw_shell_exec_external(BwShell *sh, const char *const *argv, size_t argc, const BwEnvKV *extra, size_t n)
{
    return external(sh, argv, argc, extra, n, 0, NULL);
}

int bw_shell_launch_detached(BwShell *sh, const char *cwd_opt, const char *log_opt,
                             const char *const *argv, size_t argc, uint32_t *out_pid)
{
    BwStrBuf cwd = {0};
    BwStat st;
    int status = 1, err = 0;
    Launch launch = {NULL, NULL, NULL, out_pid, publish_launch_pid, sh};
    const char *dir = cwd_opt ? cwd_opt : sh->cwd;
    if (!argc || !argv || !out_pid) return 2;
    if (!*dir || !bw_pal_resolve_path(sh->cwd, dir, &cwd) ||
        !bw_pal_stat(sh->cwd, cwd.data, true, &st) || !st.is_dir) {
        bw_ctx_printf_fd(sh, 2, "bash: --launch: invalid --cwd: %s\n", dir);
        goto done;
    }
    launch.cwd = cwd.data;
    launch.input = bw_fd_open(launch.cwd, "/dev/null", BW_OPEN_READ, &err);
    if (launch.input)
        launch.output = log_opt
            ? bw_fd_open_raw(launch.cwd, log_opt, BW_OPEN_WRITE_APPEND, &err)
            : bw_fd_open(launch.cwd, "/dev/null", BW_OPEN_WRITE_TRUNC, &err);
    if (!launch.output) {
        bw_ctx_printf_fd(sh, 2, "bash: --launch: %s: %s\n",
                         launch.input && log_opt ? log_opt : "/dev/null", strerror(err ? err : EIO));
        goto done;
    }
    BwEnvKV pwd = {"PWD", 3, launch.cwd, cwd.len};
    status = external(sh, argv, argc, &pwd, 1, 0, &launch).status;
done:
    bw_fd_release(launch.input);
    bw_fd_release(launch.output);
    bw_sb_destroy(&cwd);
    return status;
}
/* 只从未引用的字面片段识别下标和赋值运算符。 */
static bool array_key(const BwWord *w, size_t *part, size_t *end, size_t *op_len)
{
    if (!w || !w->part_count || w->parts[0].kind != BW_PART_LITERAL ||
        !w->parts[0].text.len || w->parts[0].text.data[0] != '[') return false;
    size_t depth = 1;
    for (size_t i = 0; i < w->part_count; ++i) {
        const BwWordPart *p = &w->parts[i];
        if (p->kind != BW_PART_LITERAL) continue;
        for (size_t j = i == 0 ? 1 : 0; j < p->text.len; ++j) {
            if (p->text.data[j] == '[') ++depth;
            else if (p->text.data[j] == ']' && !--depth) {
                size_t remain = p->text.len - j - 1;
                const char *op = p->text.data + j + 1;
                if (remain && op[0] == '=') *op_len = 1;
                else if (remain >= 2 && op[0] == '+' && op[1] == '=') *op_len = 2;
                else return false;
                *part = i; *end = j;
                return true;
            }
        }
    }
    return false;
}

typedef struct {
    BwStrBuf key, value;
    BwStrList fields;
    int64_t index;
    bool keyed, append;
} ArrayElement;

static bool expand_array_key(BwShell *sh, const BwWord *elem, size_t part,
                             size_t end, size_t op_len, ArrayElement *out)
{
    BwWordPart *parts = malloc(elem->part_count * sizeof(*parts));
    if (!parts) return false;
    memcpy(parts, elem->parts, elem->part_count * sizeof(*parts));
    BwWord key = {parts, part + 1, elem->has_quotes};
    parts[part].text.len = end;
    ++parts[0].text.data;
    --parts[0].text.len;
    bool ok = bw_word(sh, &key, &out->key);
    parts[part] = elem->parts[part];
    size_t start = end + 1 + op_len;
    parts[part].text.data += start;
    parts[part].text.len -= start;
    BwWord value = {parts + part, elem->part_count - part, elem->has_quotes};
    if (ok) ok = bw_word(sh, &value, &out->value);
    free(parts);
    out->keyed = true;
    out->append = op_len == 2;
    return ok;
}

static int64_t array_max_index(const BwVar *target)
{
    int64_t max = target->value ? 0 : -1;
    for (const BwArrayItem *it = target->items; it; it = it->next) {
        int64_t idx = strtoll(it->key, NULL, 10);
        if (idx > max) max = idx;
    }
    return max;
}

static bool array_store(BwShell *sh, BwVar *target, const char *key, const char *value, bool append)
{
    if (!append) return bw_array_set_var(sh, target, key, value);
    const char *old = !strcmp(key, "0") ? target->value : NULL;
    for (const BwArrayItem *it = target->items; it; it = it->next)
        if (!strcmp(it->key, key)) { old = it->value; break; }
    BwStrBuf combined = {0};
    bool ok = (!old || bw_sb_append_cstr(&combined, old)) &&
        bw_sb_append_cstr(&combined, value) && bw_array_set_var(sh, target, key, bw_text(&combined));
    bw_sb_destroy(&combined);
    return ok;
}

static bool array_assignment(BwShell *sh, const BwAssign *a, BwVar *target)
{
    if (!target || a->subscript) return false;
    unsigned attr = bw_var_attrs(target);
    if (attr & BW_VAR_READONLY) return false;
    bool assoc = (attr & BW_VAR_ASSOC_ARRAY) != 0;
    size_t part, end, op_len;
    bool alternating = assoc && a->array_count && !array_key(a->array_elems[0], &part, &end, &op_len);
    ArrayElement *items = calloc(a->array_count ? a->array_count : 1, sizeof(*items));
    if (!items) return false;
    BwExpandHooks hooks = bw_hooks(sh);
    bool ok = true;
    /* 所有右值展开完成之前，保留原数组。 */
    for (size_t i = 0; ok && i < a->array_count; ++i) {
        BwWord *elem = a->array_elems[i];
        ArrayElement *item = &items[i];
        if (!alternating && array_key(elem, &part, &end, &op_len)) {
            ok = expand_array_key(sh, elem, part, end, op_len, item);
            if (ok && !assoc)
                ok = bw_arithmetic(sh, (BwSlice){bw_text(&item->key), item->key.len}, &item->index);
            if (ok && assoc && !item->key.len) {
                bw_ctx_printf_fd(sh, 2, "bad array subscript\n");
                ok = false;
            }
        } else if (assoc && !alternating) {
            bw_ctx_printf_fd(sh, 2, "must use subscript when assigning associative array\n");
            ok = false;
        } else {
            char msg[256];
            BwExpandStatus st = bw_expand_words(&elem, 1, &hooks, &item->fields, msg, sizeof(msg));
            if (st != BW_EXP_OK) {
                if (st == BW_EXP_ERR_UNBOUND) sh->expansion_fatal = true;
                bw_ctx_printf_fd(sh, 2, "%s\n", msg);
                ok = false;
            }
        }
    }
    int64_t max = a->append && !assoc ? array_max_index(target) : -1;
    int64_t next_idx = max == INT64_MAX ? -1 : max + 1;
    if (ok && !a->append)
        ok = bw_array_clear_var(target, assoc ? BW_VAR_ASSOC_ARRAY : BW_VAR_INDEXED_ARRAY);
    const char *pending = NULL;
    for (size_t i = 0; ok && i < a->array_count; ++i) {
        ArrayElement *item = &items[i];
        if (item->keyed) {
            const char *key = bw_text(&item->key);
            char buf[32];
            if (!assoc) {
                int64_t idx = item->index;
                if (idx < 0) {
                    if (max == INT64_MAX) { ok = false; break; }
                    idx += max + 1;
                }
                if (idx < 0) { ok = false; break; }
                snprintf(buf, sizeof(buf), "%lld", (long long)idx);
                key = buf;
                next_idx = idx == INT64_MAX ? -1 : idx + 1;
                if (idx > max) max = idx;
            }
            ok = array_store(sh, target, key, bw_text(&item->value), item->append);
        } else for (size_t j = 0; ok && j < item->fields.count; ++j) {
            const char *field = item->fields.items[j];
            if (assoc) {
                if (!pending) pending = field;
                else {
                    if (*pending) ok = bw_array_set_var(sh, target, pending, field);
                    else bw_ctx_printf_fd(sh, 2, "bad array subscript\n");
                    pending = NULL;
                }
            } else {
                if (next_idx < 0) { ok = false; break; }
                char buf[32];
                snprintf(buf, sizeof(buf), "%lld", (long long)next_idx);
                ok = bw_array_set_var(sh, target, buf, field);
                if (next_idx > max) max = next_idx;
                next_idx = next_idx == INT64_MAX ? -1 : next_idx + 1;
            }
        }
    }
    if (ok && pending) {
        if (*pending) ok = bw_array_set_var(sh, target, pending, "");
        else bw_ctx_printf_fd(sh, 2, "bad array subscript\n");
    }
    for (size_t i = 0; i < a->array_count; ++i) {
        bw_sb_destroy(&items[i].key);
        bw_sb_destroy(&items[i].value);
        bw_strlist_destroy(&items[i].fields);
    }
    free(items);
    return ok;
}
static bool assignment(BwShell *sh, const BwAssign *a)
{
    if (a->is_array) {
        if (!bw_var_set_attr(sh, a->name, 0, true)) return false;
        return array_assignment(sh, a, bw_find_var(sh, a->name));
    }
    BwStrBuf v = {0}, key = {0}, combined = {0};
    bool ok = bw_word(sh, a->value, &v) && (!a->subscript || bw_word(sh, a->subscript, &key));
    const char *value = bw_text(&v);
    if (ok && a->append) {
        const char *old = a->subscript ? bw_var_array_get(sh, a->name, bw_text(&key)) : bw_var_get(sh, a->name);
        ok = (!old || bw_sb_append_cstr(&combined, old)) && bw_sb_append_cstr(&combined, value);
        value = bw_text(&combined);
    }
    if (ok) ok = a->subscript ? bw_var_array_set(sh, a->name, bw_text(&key), value) : bw_var_set(sh, a->name, value);
    bw_sb_destroy(&v); bw_sb_destroy(&key); bw_sb_destroy(&combined); return ok;
}
const BwAssign *bw_shell_compound_arg(const BwShell *sh, const char *const *argv, size_t index)
{
    if (argv != sh->declaration_argv) return NULL;
    for (size_t i = 0; i < sh->declaration_count; ++i)
        if (sh->declaration_assignments[i].declaration_word && sh->declaration_indices[i] == index)
            return &sh->declaration_assignments[i];
    return NULL;
}
bool bw_shell_assign_compound(BwShell *sh, const BwAssign *a, bool global)
{
    return global ? array_assignment(sh, a, bw_find_global_var(sh, a->name)) : assignment(sh, a);
}
static BwExecResult invoke_func(BwShell *sh, BwNamed *func, const BwStrList *args, bool suppressed)
{
    if (sh->exec_depth >= BW_MAX_EXEC_DEPTH) return depth_error(sh);
    ++sh->exec_depth;
    BwPersistentAst *ast = bw_ast_retain(func->ast);
    BwStrList old = sh->args;
    bw_strlist_init(&sh->args);
    bool ok = true;
    for (size_t i = 1; i < args->count && ok; ++i)
        ok = bw_strlist_push(&sh->args, args->items[i], strlen(args->items[i]));
    ++sh->scope; ++sh->in_func_depth;
    BwExecResult r = ok ? bw_shell_exec_node(sh, bw_ast_root(ast), suppressed) : bw_result(1);
    --sh->in_func_depth; bw_vars_pop(sh);
    bw_strlist_destroy(&sh->args); sh->args = old; bw_ast_release(ast);
    --sh->exec_depth;
    if (r.flow == BW_FLOW_RETURN) r.flow = BW_FLOW_NORMAL;
    return r;
}
static BwExecResult simple(BwShell *sh, const BwNode *node, bool suppressed)
{
    sh->had_cmdsub = false;
    BwStrList args = {0}; BwExpandHooks hooks = bw_hooks(sh); char msg[256];
    BwExecResult r = bw_result(1);
    BwFd *saved[BW_MAX_FDS] = {0}; bool changed[BW_MAX_FDS] = {0};
    bool redirect = node->redir_count != 0 || node->pipe_stderr;
    bool redirected = false;
    size_t count = node->as.simple.assignment_count;
    size_t *indices = count ? calloc(count, sizeof(*indices)) : NULL;
    if (count && !indices) goto done;
    BwExpandStatus expand_status = BW_EXP_OK;
    for (size_t i = 0; i < node->as.simple.word_count && expand_status == BW_EXP_OK; ++i) {
        const BwAssign *decl = NULL;
        for (size_t j = 0; j < count; ++j)
            if (node->as.simple.assignments[j].declaration_word == i + 1) {
                indices[j] = args.count; decl = &node->as.simple.assignments[j]; break;
            }
        if (decl) {
            if (!bw_strlist_push(&args, decl->name, strlen(decl->name))) goto done;
        } else expand_status = bw_expand_words(node->as.simple.words + i, 1, &hooks, &args, msg, sizeof(msg));
    }
    if (expand_status != BW_EXP_OK) {
        bw_ctx_printf_fd(sh, 2, "%s\n", msg);
        if (expand_status == BW_EXP_ERR_UNBOUND) sh->expansion_fatal = true;
        goto done;
    }
    if (redirect) {
        redirected = true;
        if (!bw_apply_redirs(sh, node, saved, changed)) goto done;
    }
    bool temp = false;
    for (size_t i = 0; i < count; ++i)
        if (!node->as.simple.assignments[i].declaration_word && args.count) temp = true;
    if (temp) ++sh->scope;
    for (size_t i = 0; i < node->as.simple.assignment_count; ++i) {
        const BwAssign *a = &node->as.simple.assignments[i];
        if (a->declaration_word) continue;
        if ((temp && !bw_var_temp(sh, a->name)) || !assignment(sh, a) ||
            (temp && !bw_var_set_attr(sh, a->name, BW_VAR_EXPORT, true))) {
            if (!sh->expansion_fatal && (bw_var_get_attr(sh,a->name)&BW_VAR_READONLY))
                bw_ctx_printf_fd(sh,2,"%s: readonly variable\n",a->name);
            goto restore;
        }
    }
    if (!args.count) { r = bw_result(sh->had_cmdsub ? sh->cmdsub_status : 0); goto restore; }
    if (sh->opts.xtrace) {
        bw_ctx_printf_fd(sh, 2, "+");
        for (size_t i = 0; i < args.count; ++i) bw_ctx_printf_fd(sh, 2, " %s", args.items[i]);
        bw_ctx_printf_fd(sh, 2, "\n");
    }
    BwNamed *func = bw_named_get(sh->funcs, args.items[0], strlen(args.items[0]));
    BwBuiltinFn builtin = bw_shell_lookup_builtin(sh, args.items[0]);
    if (func || builtin || (!strcmp(args.items[0], "exec") && args.count == 1)) bw_bg_notify(sh, 0);
    if (func) r = invoke_func(sh, func, &args, suppressed);
    else if (!strcmp(args.items[0], "exec") && args.count == 1) {
        sh->preserve_fds = true; r = bw_result(0);
    } else if (builtin && args.count <= INT_MAX) {
        const BwAssign *old_assign = sh->declaration_assignments;
        const size_t *old_indices = sh->declaration_indices;
        const char *const *old_argv = sh->declaration_argv;
        size_t old_count = sh->declaration_count;
        sh->declaration_assignments = node->as.simple.assignments; sh->declaration_indices = indices;
        sh->declaration_argv = (const char *const *)args.items; sh->declaration_count = count;
        r = builtin(sh, (int)args.count, sh->declaration_argv);
        sh->declaration_assignments = old_assign; sh->declaration_indices = old_indices;
        sh->declaration_argv = old_argv; sh->declaration_count = old_count;
    }
    else if (!strcmp(args.items[0], "exec")) {
        r = bw_shell_exec_external(sh, (const char *const *)(args.items + 1), args.count - 1, NULL, 0);
        if (r.flow == BW_FLOW_NORMAL) r.flow = BW_FLOW_EXIT_SHELL;
    } else r = bw_shell_exec_external(sh, (const char *const *)args.items, args.count, NULL, 0);
restore:
    if (temp) bw_vars_pop(sh);
done:
    if (redirected) {
        bool keep = sh->preserve_fds;
        if (keep && sh->procsubs) for (int i = 0; i < BW_MAX_FDS; ++i) {
            if (changed[i] && bw_fd_is_procsub_peer(sh->fds[i])) {
                /* 包括嵌套命令复制外层替换端的情况，不能让持久 FD 阻塞排空。 */
                bw_ctx_printf_fd(sh, 2, "exec: process substitution cannot persist file descriptors\n");
                keep = false; r = bw_result(1); break;
            }
        }
        for (int i = 0; i < BW_MAX_FDS; ++i) if (changed[i]) {
            if (!keep) bw_ctx_set_fd(sh, i, saved[i]);
            bw_fd_release(saved[i]);
        }
    }
    sh->preserve_fds = false;
    free(indices); bw_strlist_destroy(&args); return r;
}
static bool loop_flow(BwExecResult *r, bool *stop)
{
    *stop = false;
    if (r->flow == BW_FLOW_NORMAL) return true;
    if (r->flow == BW_FLOW_BREAK || r->flow == BW_FLOW_CONTINUE) {
        if (r->jump_levels > 1) { --r->jump_levels; return false; }
        *stop = r->flow == BW_FLOW_BREAK; r->flow = BW_FLOW_NORMAL; r->jump_levels = 0; return true;
    }
    return false;
}
static BwExecResult loop_exec(BwShell *sh, const BwNode *n, bool suppressed)
{
    BwExecResult r = bw_result(0); bool stop = false;
    ++sh->loop_depth;
    if (n->kind == BW_NODE_FOR) {
        BwStrList list = {0}; BwExpandHooks h = bw_hooks(sh); char msg[256];
        bool ok = true;
        if (n->as.for_stmt.has_in) {
            BwExpandStatus status = bw_expand_words(n->as.for_stmt.items, n->as.for_stmt.item_count, &h, &list, msg, sizeof(msg));
            ok = status == BW_EXP_OK;
            if (!ok) {
                bw_ctx_printf_fd(sh, 2, "%s\n", msg);
                if (status == BW_EXP_ERR_UNBOUND) sh->expansion_fatal = true;
            }
        }
        else for (size_t i = 0; i < sh->args.count && ok; ++i)
            ok = bw_strlist_push(&list, sh->args.items[i], strlen(sh->args.items[i]));
        if (!ok) r = bw_result(1);
        else for (size_t i = 0; i < list.count; ++i) {
            if (!bw_var_set(sh, n->as.for_stmt.var_name, list.items[i])) { r = bw_result(1); break; }
            r = bw_shell_exec_node(sh, n->as.for_stmt.body, suppressed);
            if (!loop_flow(&r, &stop) || stop) break;
        }
        bw_strlist_destroy(&list);
    } else if (n->kind == BW_NODE_ARITH_FOR) {
        int64_t v;
        if (n->as.arith_for.init.len && !bw_arithmetic(sh, n->as.arith_for.init, &v)) r = bw_result(1);
        else for (;;) {
            if (n->as.arith_for.cond.len) {
                if (!bw_arithmetic(sh, n->as.arith_for.cond, &v)) { r = bw_result(1); break; }
                if (!v) break;
            }
            r = bw_shell_exec_node(sh, n->as.arith_for.body, suppressed);
            if (!loop_flow(&r, &stop) || stop) break;
            if (n->as.arith_for.step.len && !bw_arithmetic(sh, n->as.arith_for.step, &v)) { r = bw_result(1); break; }
        }
    } else for (;;) {
        BwExecResult c = bw_shell_exec_node(sh, n->as.loop.cond, true);
        if (c.flow != BW_FLOW_NORMAL) { r = c; if (!loop_flow(&r, &stop) || stop) break; continue; }
        if ((c.status == 0) != (n->kind == BW_NODE_WHILE)) break;
        r = bw_shell_exec_node(sh, n->as.loop.body, suppressed);
        if (!loop_flow(&r, &stop) || stop) break;
    }
    --sh->loop_depth; return r;
}
BwExecResult bw_exec_inner(BwShell *sh, const BwNode *n, bool suppressed)
{
    BwExecResult r = bw_result(0);
    switch (n->kind) {
    case BW_NODE_SIMPLE: return simple(sh, n, suppressed);
    case BW_NODE_PIPELINE: return bw_pipeline(sh, n, suppressed);
    case BW_NODE_AND_OR:
        r = bw_shell_exec_node(sh, n->as.and_or.left, true);
        if (r.flow == BW_FLOW_NORMAL && ((r.status == 0) == (n->as.and_or.op == BW_AND)))
            r = bw_shell_exec_node(sh, n->as.and_or.right, suppressed);
        return r;
    case BW_NODE_LIST:
        for (size_t i = 0; i < n->as.list.item_count; ++i) {
            BwListItem *item = &n->as.list.items[i];
            r = item->async_bg ? bw_result(bw_start_background(sh, item->node) ? 0 : 1) :
                bw_shell_exec_node(sh, item->node, suppressed);
            sh->last_status = r.status;
            if (r.flow != BW_FLOW_NORMAL) break;
        }
        return r;
    case BW_NODE_SUBSHELL: {
        BwShell *ch = bw_shell_clone_subshell(sh, true);
        if (!ch) return bw_result(1);
        r = bw_shell_exec_node(ch, n->as.group.body, suppressed);
        bw_shell_run_exit_trap(ch); bw_shell_destroy(ch);
        if (r.flow != BW_FLOW_CANCELLED) r.flow = BW_FLOW_NORMAL;
        return r;
    }
    case BW_NODE_BRACE_GROUP: return bw_shell_exec_node(sh, n->as.group.body, suppressed);
    case BW_NODE_IF:
        for (size_t i = 0; i < n->as.if_stmt.branch_count; ++i) {
            BwIfBranch *b = &n->as.if_stmt.branches[i];
            r = bw_shell_exec_node(sh, b->cond, true);
            if (r.flow != BW_FLOW_NORMAL) return r;
            if (!r.status) return bw_shell_exec_node(sh, b->body, suppressed);
        }
        return bw_shell_exec_node(sh, n->as.if_stmt.else_body, suppressed);
    case BW_NODE_FOR: case BW_NODE_ARITH_FOR: case BW_NODE_WHILE: case BW_NODE_UNTIL:
        return loop_exec(sh, n, suppressed);
    case BW_NODE_CASE: {
        BwStrBuf value = {0}; bool falling = false;
        if (!bw_word(sh, n->as.case_stmt.word, &value)) { bw_sb_destroy(&value); return bw_result(1); }
        for (size_t i = 0; i < n->as.case_stmt.item_count; ++i) {
            BwCaseItem *item = &n->as.case_stmt.items[i]; bool match = falling;
            for (size_t j = 0; j < item->pattern_count && !match; ++j) {
                BwStrBuf p = {0};
                if (bw_pattern_word(sh, item->patterns[j], &p, false))
                    match = bw_pattern_match(bw_text(&p), p.len, bw_text(&value), value.len, sh->opts.nocasematch);
                bw_sb_destroy(&p);
            }
            if (match) {
                r = bw_shell_exec_node(sh, item->body, suppressed);
                if (r.flow != BW_FLOW_NORMAL || item->term == BW_CASE_BREAK) break;
                falling = item->term == BW_CASE_FALLTHROUGH;
            }
        }
        bw_sb_destroy(&value); return r;
    }
    case BW_NODE_FUNC_DEF: {
        /* 解析器把函数尾部重定向放在定义节点；执行时随函数体生效。 */
        BwNode body = *n->as.func_def.body;
        if (n->redir_count) {
            body.redirs = n->redirs;
            body.redir_count = n->redir_count;
        }
        BwPersistentAst *ast = bw_ast_persist(&body);
        bool ok = ast && bw_named_set(&sh->funcs, n->as.func_def.name, NULL, ast);
        if (ast) bw_ast_release(ast);
        return bw_result(ok ? 0 : 1);
    }
    case BW_NODE_COND: return bw_cond_eval(sh, n->as.cond.expr);
    case BW_NODE_ARITH_CMD: {
        int64_t v;
        return bw_result(bw_arithmetic(sh, n->as.arith_cmd.expr, &v) && v ? 0 : 1);
    }
    }
    return bw_result(2);
}
BwExecResult bw_exec_trap(BwShell *sh, const char *sig, BwExecResult saved)
{
    const char *action = bw_shell_get_trap(sh, sig);
    if (!action || sh->in_trap) return saved;
    char *copy = bw_dup(action, strlen(action));
    if (!copy) return saved;
    sh->in_trap = true; sh->last_status = saved.status;
    BwExecResult r = bw_shell_eval(sh, copy, strlen(copy), sig);
    sh->in_trap = false; free(copy);
    sh->last_status = r.flow == BW_FLOW_NORMAL ? saved.status : r.status;
    return r.flow == BW_FLOW_NORMAL ? saved : r;
}
BwExecResult bw_shell_exec_node(BwShell *sh, const BwNode *node, bool suppressed)
{
    if (!node) return bw_result(0);
    suppressed |= sh->suppress;
    if (bw_cancel_is_set(sh->cancel)) return (BwExecResult){BW_FLOW_CANCELLED, 130, 0};
    if (sh->node_depth >= BW_MAX_NODE_DEPTH) return depth_error(sh);
    ++sh->node_depth;
    BwActiveProcSub *procsub_mark = sh->procsubs;
    bool registered = bw_cancel_register_thread(sh->cancel);
    bool old_suppress = sh->suppress; sh->suppress = suppressed;
    BwFd *saved[BW_MAX_FDS] = {0}; bool changed[BW_MAX_FDS] = {0};
    bool redirect = (node->redir_count || node->pipe_stderr) && node->kind != BW_NODE_FUNC_DEF && node->kind != BW_NODE_SIMPLE;
    sh->preserve_fds = false;
    BwExecResult r;
    if (redirect && !bw_apply_redirs(sh, node, saved, changed)) r = bw_result(1);
    else {
        r = node->kind == BW_NODE_SIMPLE ? bw_exec_trap(sh, "DEBUG", bw_result(sh->last_status)) : bw_result(0);
        if (r.flow == BW_FLOW_NORMAL) r = bw_exec_inner(sh, node, suppressed);
    }
    if (redirect) {
        for (int i = 0; i < BW_MAX_FDS; ++i) if (changed[i]) {
            bw_ctx_set_fd(sh, i, saved[i]);
            bw_fd_release(saved[i]);
        }
    }
    sh->preserve_fds = false;
    bw_procsub_cleanup(sh, procsub_mark);
    sh->suppress = old_suppress;
    if (bw_cancel_is_set(sh->cancel)) r = (BwExecResult){BW_FLOW_CANCELLED, 130, 0};
    if (sh->expansion_fatal) {
        sh->expansion_fatal = false;
        r = sh->opts.interactive ? bw_result(1) : (BwExecResult){BW_FLOW_EXIT_SHELL, 127, 0};
    }
    sh->last_status = r.status;
    if (node->kind == BW_NODE_SIMPLE || node->kind == BW_NODE_COND || node->kind == BW_NODE_ARITH_CMD || node->kind == BW_NODE_SUBSHELL)
        bw_record_pipeline(sh, &r.status, 1);
    bool check = node->kind == BW_NODE_SIMPLE || node->kind == BW_NODE_COND || node->kind == BW_NODE_ARITH_CMD ||
        node->kind == BW_NODE_SUBSHELL || (node->kind == BW_NODE_PIPELINE && !node->as.pipeline.negated && node->as.pipeline.cmd_count > 1);
    if (r.flow == BW_FLOW_NORMAL && r.status && check && !suppressed && !sh->in_trap) {
        r = bw_exec_trap(sh, "ERR", r);
        if (r.flow == BW_FLOW_NORMAL && sh->opts.errexit) r.flow = BW_FLOW_EXIT_SHELL;
    }
    if (registered) bw_cancel_unregister_thread(sh->cancel);
    --sh->node_depth;
    return r;
}
static const char *alias(const char *s, size_t n, void *ud) { return bw_shell_get_alias(ud, s, n); }
BwExecResult bw_shell_eval(BwShell *sh, const char *src, size_t len, const char *source_name)
{
    if (sh->exec_depth >= BW_MAX_EXEC_DEPTH) return depth_error(sh);
    ++sh->exec_depth;
    BwArena arena; bw_arena_init(&arena, 4096);
    BwParseOpts opts = {alias, sh, true, 0};
    BwParseResult p = bw_parse_script(&arena, src, len, &opts);
    BwExecResult r = bw_result(0);
    bool reg = bw_cancel_register_thread(sh->cancel);
    if (p.status == BW_PARSE_OK) r = bw_shell_exec_node(sh, p.root, sh->suppress);
    else if (p.status != BW_PARSE_EOF) {
        bw_ctx_printf_fd(sh, 2, "%s: line %u: syntax error: %s\n", source_name && strcmp(source_name,"-c") ? source_name : "bash", (unsigned)p.err_line, p.err_msg);
        r = bw_result(2);
    }
    if (reg) bw_cancel_unregister_thread(sh->cancel);
    bw_arena_destroy(&arena); --sh->exec_depth;
    if (!sh->exec_depth && sh->depth_exceeded) {
        if (sh->opts.interactive) r = bw_result(1);
        sh->depth_exceeded = false;
    }
    sh->last_status = r.status;
    if (r.flow == BW_FLOW_CANCELLED && reg && sh->own_job) {
        bw_cancel_reset(sh->cancel);
        r = bw_exec_trap(sh, "INT", r);
    }
    return r;
}
void bw_shell_preserve_fds(BwShell *sh) { sh->preserve_fds = true; }
BwExecResult bw_shell_source(BwShell *sh, const char *src, size_t len,
                             const char *name, const char *const *args, size_t argc)
{
    BwStrList old = sh->args;
    if (argc) {
        bw_strlist_init(&sh->args);
        for (size_t i = 0; i < argc; ++i) {
            if (!bw_strlist_push(&sh->args, args[i], strlen(args[i]))) {
                bw_strlist_destroy(&sh->args); sh->args = old;
                return bw_result(1);
            }
        }
    }
    ++sh->source_depth;
    BwExecResult r = bw_shell_eval(sh, src, len, name);
    --sh->source_depth;
    if (argc) { bw_strlist_destroy(&sh->args); sh->args = old; }
    if (r.flow == BW_FLOW_RETURN) r.flow = BW_FLOW_NORMAL;
    return r;
}
bool bw_shell_can_return(const BwShell *sh) { return sh->source_depth || sh->in_func_depth; }
void bw_shell_run_exit_trap(BwShell *sh)
{
    if (!sh->exit_trap_done) {
        sh->exit_trap_done = true;
        (void)bw_exec_trap(sh, "EXIT", bw_result(sh->last_status));
    }
}
