#include "runtime/bw_internal.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdatomic.h>

/* 克隆上下文跨线程释放；底层 Job 与取消令牌存活到最后一个引用。 */
struct BwJobOwner {
    atomic_uint refs;
    BwJob *job;
};
struct BwCancelOwner {
    atomic_uint refs;
    BwCancelToken *token;
    bool owned;
};
static BwJobOwner *job_owner_create(void)
{
    BwJobOwner *o = malloc(sizeof(*o));
    if (!o) return NULL;
    o->job = bw_job_create();
    if (!o->job) { free(o); return NULL; }
    atomic_init(&o->refs, 1);
    return o;
}
static void job_owner_release(BwJobOwner *o)
{
    if (o && atomic_fetch_sub_explicit(&o->refs, 1, memory_order_acq_rel) == 1) {
        bw_job_destroy(o->job); free(o);
    }
}
static BwCancelOwner *cancel_owner_create(BwCancelToken *token)
{
    BwCancelOwner *o = malloc(sizeof(*o));
    if (!o) return NULL;
    o->owned = !token;
    o->token = token ? token : bw_cancel_create();
    if (!o->token) { free(o); return NULL; }
    atomic_init(&o->refs, 1);
    return o;
}
BwCancelOwner *bw_cancel_owner_retain(BwCancelOwner *o)
{
    if (o) atomic_fetch_add_explicit(&o->refs, 1, memory_order_relaxed);
    return o;
}
void bw_cancel_owner_release(BwCancelOwner *o)
{
    if (o && atomic_fetch_sub_explicit(&o->refs, 1, memory_order_acq_rel) == 1) {
        if (o->owned) bw_cancel_destroy(o->token);
        free(o);
    }
}
BwNamed *bw_named_get(BwNamed *v, const char *name, size_t n)
{
    for (; v; v = v->next)
        if (strlen(v->name) == n && !memcmp(v->name, name, n)) return v;
    return NULL;
}
bool bw_named_set(BwNamed **head, const char *name, const char *value, BwPersistentAst *ast)
{
    char *copy = value ? bw_dup(value, strlen(value)) : NULL;
    if (value && !copy) return false;
    BwNamed *v = bw_named_get(*head, name, strlen(name));
    if (!v) {
        v = calloc(1, sizeof(*v));
        if (!v) { free(copy); return false; }
        v->name = bw_dup(name, strlen(name));
        if (!v->name) { free(v); free(copy); return false; }
        v->next = *head; *head = v;
    }
    BwPersistentAst *p = ast ? bw_ast_retain(ast) : NULL;
    if (v->ast) bw_ast_release(v->ast);
    free(v->value); v->value = copy; v->ast = p;
    return true;
}
bool bw_named_remove(BwNamed **head, const char *name, size_t n)
{
    while (*head) {
        BwNamed *v = *head;
        if (strlen(v->name) == n && !memcmp(v->name, name, n)) {
            *head = v->next; v->next = NULL; bw_named_free(v); return true;
        }
        head = &v->next;
    }
    return false;
}
void bw_named_free(BwNamed *v)
{
    while (v) {
        BwNamed *next = v->next; free(v->name); free(v->value);
        if (v->ast) bw_ast_release(v->ast);
        free(v); v = next;
    }
}
bool bw_named_clone(BwNamed **dst, BwNamed *src)
{
    for (; src; src = src->next)
        if (!bw_named_set(dst, src->name, src->value, src->ast)) return false;
    return true;
}
static void host_env(const char *name, size_t n, const char *val, size_t len, void *ud)
{
    BwShell *sh = ud;
    char *key = bw_dup(name, n), *value = bw_dup(val, len);
#ifdef _WIN32
    static const char *const canonical[] = {"PATH", "HOME", "TMPDIR", "USERPROFILE", "TEMP", "TMP",
        "RAWBASH_TOOLS_PRECEDENCE", "RAWBASH_TOOLS_DIR"};
    if (key) {
        for (size_t i = 0; i < sizeof(canonical)/sizeof(canonical[0]); ++i) {
            const char *canon = canonical[i];
            if (strlen(canon) != n) continue;
            size_t j = 0;
            for (; j < n; ++j) {
                char c = key[j];
                if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
                if (c != canon[j]) break;
            }
            if (j == n) { memcpy(key, canon, n); break; }
        }
    }
#endif
    if (key && value) {
        bw_var_set(sh, key, value);
        bw_var_set_attr(sh, key, BW_VAR_EXPORT, true);
    }
    free(key); free(value);
}
static atomic_uint_least64_t next_job_owner_id = 1;

BwShell *bw_shell_create(void)
{
    BwShell *sh = calloc(1, sizeof(*sh));
    if (!sh) return NULL;
    sh->job_owner_id = atomic_fetch_add_explicit(&next_job_owner_id, 1, memory_order_relaxed);
    bw_strlist_init(&sh->args);
    sh->opts.braceexpand = true;
    sh->job_owner = job_owner_create(); sh->own_job = true;
    sh->background = bw_background_create();
    sh->cancel_owner = cancel_owner_create(NULL);
    if (sh->job_owner) sh->job = sh->job_owner->job;
    if (sh->cancel_owner) sh->cancel = sh->cancel_owner->token;
    BwStrBuf cwd; bw_sb_init(&cwd);
    if (bw_pal_getcwd(&cwd)) sh->cwd = bw_sb_detach(&cwd, NULL);
    bw_sb_destroy(&cwd);
    if (sh->cwd) sh->pwd = bw_dup(sh->cwd, strlen(sh->cwd));
    sh->arg0 = bw_dup("bash", 4);
    for (int i = 0; i < 3; ++i) sh->fds[i] = bw_fd_std(i);
    if (!sh->cwd || !sh->pwd || !sh->arg0 || !sh->cancel || !sh->job || !sh->background) {
        bw_shell_destroy(sh); return NULL;
    }
    bw_pal_iter_host_env(host_env, sh);
    const char *level = bw_var_get(sh, "SHLVL");
    long n = level ? strtol(level, NULL, 10) : 0;
    char buf[32]; snprintf(buf, sizeof(buf), "%ld", n >= 0 && n < 999 ? n + 1 : 1);
    bw_var_set(sh, "SHLVL", buf); bw_var_set_attr(sh, "SHLVL", BW_VAR_EXPORT, true);
    bw_var_set(sh, "PWD", sh->pwd); bw_var_set_attr(sh, "PWD", BW_VAR_EXPORT, true);
    bw_var_set(sh, "IFS", " \t\n");
    bw_var_set(sh, "OPTIND", "1");
    bw_var_set(sh, "OPTERR", "1");
    bw_sync_dirstack(sh);
    bw_var_set(sh, "BASH_VERSION", "5.2.0(1)-bashwin");
#ifdef _WIN32
    bw_var_set(sh, "OSTYPE", "mswin");
    if (!bw_var_get(sh, "HOME")) {
        const char *home = bw_var_get(sh, "USERPROFILE");
        if (home && bw_var_set(sh, "HOME", home)) bw_var_set_attr(sh, "HOME", BW_VAR_EXPORT, true);
    }
    if (!bw_var_get(sh, "TMPDIR")) {
        const char *temp = bw_var_get(sh, "TEMP");
        if (!temp || !*temp) temp = bw_var_get(sh, "TMP");
        if (temp && *temp && bw_var_set(sh, "TMPDIR", temp))
            bw_var_set_attr(sh, "TMPDIR", BW_VAR_EXPORT, true);
    }
#elif defined(__APPLE__)
    bw_var_set(sh, "OSTYPE", "darwin");
#else
    bw_var_set(sh, "OSTYPE", "linux-gnu");
#endif
    return sh;
}
void bw_shell_destroy(BwShell *sh)
{
    if (!sh) return;
    bw_fd_release(sh->bg_notify);
    for (int i = 0; i < BW_MAX_FDS; ++i) bw_fd_release(sh->fds[i]);
    if (sh->own_job) bw_wait_background(sh);
    bw_background_release(sh->background);
    bw_vars_free(sh->vars);
    bw_named_free(sh->aliases); bw_named_free(sh->funcs); bw_named_free(sh->traps);
    bw_strlist_destroy(&sh->dirs);
    bw_strlist_destroy(&sh->args); free(sh->arg0); free(sh->cwd); free(sh->pwd);
    job_owner_release(sh->job_owner);
    bw_cancel_owner_release(sh->cancel_owner);
    free(sh);
}
BwShell *bw_shell_clone_subshell(const BwShell *p, bool bump)
{
    BwShell *sh = calloc(1, sizeof(*sh));
    if (!sh) return NULL;
    sh->job_owner_id = atomic_fetch_add_explicit(&next_job_owner_id, 1, memory_order_relaxed);
    sh->opts = p->opts; sh->lookup = p->lookup;
    sh->background = bw_background_retain(p->background);
    sh->bg_current = p->bg_current;
    sh->exec_depth = p->exec_depth; sh->node_depth = p->node_depth;
    sh->job = p->job; sh->cancel = p->cancel;
    sh->job_owner = p->job_owner; sh->cancel_owner = bw_cancel_owner_retain(p->cancel_owner);
    if (sh->job_owner) atomic_fetch_add_explicit(&sh->job_owner->refs, 1, memory_order_relaxed);
    sh->scope = p->scope; sh->source_depth = p->source_depth; sh->in_func_depth = p->in_func_depth; sh->loop_depth = p->loop_depth;
    sh->subshell_depth = p->subshell_depth + (bump ? 1u : 0u);
    sh->last_status = p->last_status; sh->last_bg_pid = p->last_bg_pid;
    sh->suppress = p->suppress; sh->in_trap = p->in_trap;
    sh->cwd = bw_dup(p->cwd, strlen(p->cwd)); sh->pwd = bw_dup(p->pwd, strlen(p->pwd));
    bw_strlist_init(&sh->args);
    bw_shell_set_args(sh, p->arg0, (const char *const *)p->args.items, p->args.count);
    for (size_t i = 0; i < p->dirs.count; ++i) {
        if (!bw_strlist_push(&sh->dirs, p->dirs.items[i], strlen(p->dirs.items[i]))) {
            bw_shell_destroy(sh); return NULL;
        }
    }
    if (!sh->cwd || !sh->pwd || !sh->arg0 || !bw_vars_clone(sh, p) ||
        !bw_named_clone(&sh->aliases, p->aliases) || !bw_named_clone(&sh->funcs, p->funcs)) {
        bw_shell_destroy(sh); return NULL;
    }
    for (BwNamed *t = p->traps; t; t = t->next) {
        if (t->value && !*t->value && !bw_named_set(&sh->traps, t->name, "", NULL)) {
            bw_shell_destroy(sh); return NULL;
        }
    }
    for (int i = 0; i < BW_MAX_FDS; ++i) sh->fds[i] = bw_fd_retain(p->fds[i]);
    return sh;
}
BwFd *bw_ctx_get_fd(BwShell *sh, int fd) { return fd >= 0 && fd < BW_MAX_FDS ? sh->fds[fd] : NULL; }
void bw_ctx_set_fd(BwShell *sh, int fd, BwFd *f)
{
    if (fd >= 0 && fd < BW_MAX_FDS) {
        BwFd *copy = bw_fd_retain(f);
        bw_fd_release(sh->fds[fd]); sh->fds[fd] = copy;
    }
}
ptrdiff_t bw_ctx_write_fd(BwShell *sh, int fd, const void *buf, size_t len)
{
    BwFd *f = bw_ctx_get_fd(sh, fd);
    if (!f) return -1;
    size_t off = 0;
    while (off < len) {
        ptrdiff_t n = bw_fd_write(f, (const char *)buf + off, len - off, NULL);
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return (ptrdiff_t)off;
}
ptrdiff_t bw_ctx_printf_fd(BwShell *sh, int fd, const char *fmt, ...)
{
    va_list ap, cp; va_start(ap, fmt); va_copy(cp, ap);
    int n = vsnprintf(NULL, 0, fmt, cp); va_end(cp);
    if (n < 0) { va_end(ap); return -1; }
    char *buf = malloc((size_t)n + 1);
    if (!buf) { va_end(ap); return -1; }
    vsnprintf(buf, (size_t)n + 1, fmt, ap); va_end(ap);
    ptrdiff_t r = bw_ctx_write_fd(sh, fd, buf, (size_t)n); free(buf); return r;
}
void bw_shell_set_builtin_lookup(BwShell *sh, BwBuiltinLookupFn fn) { sh->lookup = fn; }
BwBuiltinFn bw_shell_lookup_builtin(const BwShell *sh, const char *name) { return sh->lookup ? sh->lookup(name, strlen(name)) : NULL; }
void bw_shell_set_args(BwShell *sh, const char *arg0, const char *const *args, size_t argc)
{
    char *name = bw_dup(arg0, strlen(arg0));
    BwStrList list; bw_strlist_init(&list);
    bool ok = name != NULL;
    for (size_t i = 0; ok && i < argc; ++i) ok = bw_strlist_push(&list, args[i], strlen(args[i]));
    if (!ok) { free(name); bw_strlist_destroy(&list); return; }
    free(sh->arg0); sh->arg0 = name;
    bw_strlist_destroy(&sh->args); sh->args = list;
}
bool bw_shell_shift(BwShell *sh, size_t n)
{
    if (n > sh->args.count) return false;
    for (size_t i = 0; i < n; ++i) free(sh->args.items[i]);
    if (n) memmove(sh->args.items, sh->args.items + n, (sh->args.count - n) * sizeof(char *));
    sh->args.count -= n; return true;
}
void bw_shell_set_cancel_token(BwShell *sh, BwCancelToken *tok)
{
    if (tok && tok == sh->cancel) return;
    BwCancelOwner *owner = cancel_owner_create(tok);
    if (!owner) return;
    /* 后台任务拥有独立令牌，替换前台令牌不影响它们。 */
    bw_cancel_owner_release(sh->cancel_owner);
    sh->cancel_owner = owner; sh->cancel = owner->token;
}
BwCancelToken *bw_shell_get_cancel_token(BwShell *sh) { return sh->cancel; }
void bw_shell_set_history(BwShell *sh, BwHistory *hist) { sh->history = hist; }
BwHistory *bw_shell_get_history(BwShell *sh) { return sh->history; }
const char *bw_shell_cwd(const BwShell *sh) { return sh->cwd; }
const char *bw_shell_pwd(const BwShell *sh) { return sh->pwd; }
bool bw_sync_dirstack(BwShell *sh)
{
    if (!bw_var_array_clear(sh, "DIRSTACK", BW_VAR_INDEXED_ARRAY) ||
        !bw_var_array_append(sh, "DIRSTACK", sh->pwd)) return false;
    for (size_t i = 0; i < sh->dirs.count; ++i)
        if (!bw_var_array_append(sh, "DIRSTACK", sh->dirs.items[i])) return false;
    return true;
}
bool bw_reconcile_dirstack(BwShell *sh)
{
    BwVar *v = bw_find_var(sh, "DIRSTACK");
    if (!v || !(v->attrs & BW_VAR_INDEXED_ARRAY)) return true;
    for (BwArrayItem *it = v->items; it; it = it->next) {
        int64_t index = strtoll(it->key, NULL, 10);
        if (index <= 0 || (uint64_t)index > sh->dirs.count) continue;
        char **slot = &sh->dirs.items[(size_t)index - 1];
        if (!strcmp(*slot, it->value)) continue;
        char *copy = bw_dup(it->value, strlen(it->value));
        if (!copy) return false;
        free(*slot); *slot = copy;
    }
    return true;
}
bool bw_shell_chdir(BwShell *sh, const char *target, bool logical)
{
    if (!bw_reconcile_dirstack(sh)) return false;
    BwStrBuf path; bw_sb_init(&path);
    BwStat st = {0};
    bool ok = bw_pal_resolve_path(logical ? sh->pwd : sh->cwd, target, &path) &&
        bw_pal_stat(sh->cwd, bw_text(&path), true, &st) && st.is_dir;
    if (ok) {
        char *pwd = bw_dup(bw_text(&path), path.len);
        if (!pwd) ok = false;
        else {
            bw_var_set(sh, "OLDPWD", sh->pwd);
            free(sh->pwd); sh->pwd = pwd;
            free(sh->cwd); sh->cwd = bw_sb_detach(&path, NULL);
            bw_var_set(sh, "PWD", pwd);
            bw_sync_dirstack(sh);
        }
    }
    bw_sb_destroy(&path); return ok;
}
static bool valid_signal(const char *s) { return !strcmp(s, "EXIT") || !strcmp(s, "INT") || !strcmp(s, "ERR") || !strcmp(s, "DEBUG"); }
bool bw_shell_set_trap(BwShell *sh, const char *sig, const char *action)
{
    if (!valid_signal(sig)) return false;
    if (!action) { bw_named_remove(&sh->traps, sig, strlen(sig)); return true; }
    return bw_named_set(&sh->traps, sig, action, NULL);
}
const char *bw_shell_get_trap(const BwShell *sh, const char *sig)
{
    BwNamed *v = bw_named_get(sh->traps, sig, strlen(sig)); return v ? v->value : NULL;
}
bool bw_shell_set_alias(BwShell *sh, const char *name, const char *val) { return bw_named_set(&sh->aliases, name, val, NULL); }
bool bw_shell_unset_alias(BwShell *sh, const char *name) { return bw_named_remove(&sh->aliases, name, strlen(name)); }
const char *bw_shell_get_alias(const BwShell *sh, const char *name, size_t n)
{
    BwNamed *v = bw_named_get(sh->aliases, name, n); return v ? v->value : NULL;
}
const BwNode *bw_shell_get_func(const BwShell *sh, const char *name, size_t n)
{
    BwNamed *v = bw_named_get(sh->funcs, name, n);
    return v ? bw_ast_root(v->ast) : NULL;
}
bool bw_shell_has_func(const BwShell *sh, const char *name, size_t n) { return bw_shell_get_func(sh, name, n) != NULL; }
bool bw_shell_unset_func(BwShell *sh, const char *name, size_t n) { return bw_named_remove(&sh->funcs, name, n); }
static void iter(BwNamed *v, BwNameIterFn fn, void *ud)
{
    for (; v; v = v->next) if (!fn(v->name, v->value, ud)) break;
}
void bw_shell_iter_traps(const BwShell *sh, BwNameIterFn fn, void *ud) { iter(sh->traps, fn, ud); }
void bw_shell_iter_aliases(const BwShell *sh, BwNameIterFn fn, void *ud) { iter(sh->aliases, fn, ud); }
void bw_shell_iter_funcs(const BwShell *sh, BwNameIterFn fn, void *ud) { iter(sh->funcs, fn, ud); }
BwShellOpts *bw_shell_opts(BwShell *sh) { return &sh->opts; }
const char *bw_shell_arg0(const BwShell *sh) { return sh->arg0; }
size_t bw_shell_argc(const BwShell *sh) { return sh->args.count; }
const char *bw_shell_arg(const BwShell *sh, size_t i) { return i < sh->args.count ? sh->args.items[i] : NULL; }
int bw_shell_last_status(const BwShell *sh) { return sh->last_status; }
void bw_shell_set_last_status(BwShell *sh, int n) { sh->last_status = n & 255; }
uint32_t bw_shell_last_bg_pid(const BwShell *sh) { return sh->last_bg_pid; }
size_t bw_shell_func_depth(const BwShell *sh) { return sh->in_func_depth; }
size_t bw_shell_loop_depth(const BwShell *sh) { return sh->loop_depth; }
size_t bw_shell_subshell_depth(const BwShell *sh) { return sh->subshell_depth; }
