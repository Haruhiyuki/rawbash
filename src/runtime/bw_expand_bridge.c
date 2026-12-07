#include "runtime/bw_internal.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdatomic.h>

static bool get_var(const char *name, size_t len, const char *sub, BwStrBuf *out, bool *set, void *ud)
{
    BwShell *sh = ud;
    char *key = bw_dup(name, len);
    if (!key) return false;
    const char *v = NULL;
    char idx[32];
    if (sub && !(bw_var_get_attr(sh, key) & BW_VAR_ASSOC_ARRAY)) {
        int64_t n;
        if (!bw_arithmetic(sh, (BwSlice){sub, strlen(sub)}, &n)) { free(key); return false; }
        snprintf(idx, sizeof(idx), "%" PRId64, n); sub = idx;
    }
    if (sub) v = bw_var_array_get(sh, key, sub);
    else if (len && strspn(key, "0123456789") == len) {
        unsigned long n = strtoul(key, NULL, 10);
        v = n == 0 ? sh->arg0 : bw_shell_arg(sh, n - 1);
    } else v = bw_var_get(sh, key);
    *set = v != NULL;
    bool ok = !v || bw_sb_append_cstr(out, v);
    free(key); return ok;
}
static bool set_var(const char *name, size_t len, const char *sub, const char *val, size_t n, void *ud)
{
    BwShell *sh = ud;
    char *key = bw_dup(name, len), *value = bw_dup(val, n);
    bool ok = key && value && (sub ? bw_var_array_set(sh, key, sub, value) : bw_var_set(sh, key, value));
    free(key); free(value); return ok;
}
static bool get_array(const char *name, size_t len, BwStrList *out, bool *set, void *ud)
{
    BwShell *sh = ud;
    if (len == 1 && (name[0] == '@' || name[0] == '*')) {
        *set = true;
        for (size_t i = 0; i < sh->args.count; ++i)
            if (!bw_strlist_push(out, sh->args.items[i], strlen(sh->args.items[i]))) return false;
        return true;
    }
    char *key = bw_dup(name, len);
    if (!key) return false;
    *set = bw_find_var(sh, key) != NULL;
    bool ok = bw_var_array_all(sh, key, out); free(key); return ok;
}
static bool get_keys(const char *name, size_t len, BwStrList *out, bool *set, void *ud)
{
    BwShell *sh = ud;
    char *key = bw_dup(name, len);
    if (!key) return false;
    *set = bw_find_var(sh, key) != NULL;
    bool ok = bw_var_array_keys(sh, key, out); free(key); return ok;
}
static bool is_assoc(const char *name, size_t len, void *ud)
{
    BwShell *sh = ud;
    char *key = bw_dup(name, len);
    if (!key) return false;
    bool res = (bw_var_get_attr(sh, key) & BW_VAR_ASSOC_ARRAY) != 0;
    free(key);
    return res;
}
static bool special(const char *name, BwStrBuf *out, void *ud)
{
    BwShell *sh = ud;
    if (!strcmp(name, "BASH_SUBSHELL")) return bw_sb_appendf(out, "%zu", sh->subshell_depth);
    switch (*name) {
    case '?': return bw_sb_appendf(out, "%d", sh->last_status);
    case '$': return bw_sb_appendf(out, "%u", (unsigned)bw_pal_current_pid());
    case '!': return !sh->last_bg_pid || bw_sb_appendf(out, "%u", (unsigned)sh->last_bg_pid);
    case '#': return bw_sb_appendf(out, "%zu", sh->args.count);
    case '0': return bw_sb_append_cstr(out, sh->arg0);
    case '-':
        if (sh->opts.errexit && !bw_sb_push_char(out, 'e')) return false;
        if (sh->opts.noglob && !bw_sb_push_char(out, 'f')) return false;
        if (sh->opts.interactive && !bw_sb_push_char(out, 'i')) return false;
        if (sh->opts.nounset && !bw_sb_push_char(out, 'u')) return false;
        if (sh->opts.xtrace && !bw_sb_push_char(out, 'x')) return false;
        if (sh->opts.braceexpand && !bw_sb_push_char(out, 'B')) return false;
        if (sh->opts.noclobber && !bw_sb_push_char(out, 'C')) return false;
        return true;
    default: return false;
    }
}
typedef struct { BwShell *sh; const char *src; size_t len; BwExecResult result; } CmdSub;
static void cmdsub_worker(void *ud)
{
    CmdSub *c = ud;
    bool reg = bw_cancel_register_thread(c->sh->cancel);
    c->result = bw_shell_eval(c->sh, c->src, c->len, "command substitution");
    bw_shell_run_exit_trap(c->sh);
    if (reg) bw_cancel_unregister_thread(c->sh->cancel);
    bw_shell_destroy(c->sh);
}
static bool cmdsub(const char *src, size_t len, BwStrBuf *out, int *status, void *ud)
{
    BwShell *sh = ud;
    BwShell *child = bw_shell_clone_subshell(sh, true);
    BwFd *r = NULL, *w = NULL;
    if (!child || !bw_fd_pipe(&r, &w, NULL)) { bw_shell_destroy(child); return false; }
    child->opts.errexit = false;
    bw_ctx_set_fd(child, 1, w); bw_fd_release(w);
    CmdSub task = {child, src, len, {0}};
    BwThread *t = bw_thread_spawn(cmdsub_worker, &task);
    if (!t) { bw_shell_destroy(child); bw_fd_release(r); return false; }
    char buf[8192]; ptrdiff_t n; bool ok = true;
    while ((n = bw_fd_read(r, buf, sizeof(buf), NULL)) > 0)
        if (!bw_sb_append(out, buf, (size_t)n)) { ok = false; break; }
    bw_fd_release(r); bw_thread_join(t);
    if (sh->opts.igncr && out->len) {
        size_t pos = 0;
        for (size_t i = 0; i < out->len; ++i)
            if (out->data[i] != '\r' || (i + 1 < out->len && out->data[i + 1] != '\n'))
                out->data[pos++] = out->data[i];
        out->data[pos] = 0; out->len = pos;
    }
    *status = task.result.status;
    sh->had_cmdsub = true; sh->cmdsub_status = *status;
    return ok && n >= 0 && task.result.flow != BW_FLOW_CANCELLED;
}
struct BwActiveProcSub {
    BwActiveProcSub *next;
    BwProcSub *pipe;
    BwThread *worker, *watcher;
    BwShell *child;
    BwCancelOwner *owner;
    BwCancelToken *cancel, *parent_cancel;
    char *src;
    size_t len;
    bool for_read;
    atomic_bool finished;
};
static void procsub_eval(void *ud)
{
    BwActiveProcSub *p = ud;
    bool reg = bw_cancel_register_thread(p->cancel);
    (void)bw_shell_eval(p->child, p->src, p->len, "process substitution");
    bw_shell_run_exit_trap(p->child);
    if (reg) bw_cancel_unregister_thread(p->cancel);
    bw_shell_destroy(p->child);
}
/* 子取消独立于父；父取消则必须同时唤醒子求值和通道泵。 */
static void procsub_watch(void *ud)
{
    BwActiveProcSub *p = ud;
    while (!atomic_load(&p->finished)) {
        if (bw_cancel_is_set(p->parent_cancel)) {
            bw_cancel_trigger(p->cancel);
            break;
        }
        (void)bw_pal_sleep_ms(10, p->parent_cancel);
    }
}
static bool procsub(bool for_read, const char *src, size_t len, BwStrBuf *out, void *ud)
{
    BwShell *sh = ud;
    BwActiveProcSub *p = calloc(1, sizeof(*p));
    if (!p) return false;
    atomic_init(&p->finished, false);
    p->for_read = for_read; p->len = len; p->parent_cancel = sh->cancel;
    p->src = bw_dup(src, len);
    p->child = bw_shell_clone_subshell(sh, true);
    if (!p->src || !p->child) goto fail;
    bw_shell_set_cancel_token(p->child, NULL);
    if (p->child->cancel == sh->cancel) goto fail;
    p->cancel = p->child->cancel;
    p->owner = bw_cancel_owner_retain(p->child->cancel_owner);
    BwFd *fd = NULL;
    p->pipe = bw_pal_procsub_create(for_read, p->cancel, &fd, out, NULL);
    if (!p->pipe) goto fail;
    bw_ctx_set_fd(p->child, for_read ? 1 : 0, fd);
    bw_fd_release(fd);
    p->watcher = bw_thread_spawn(procsub_watch, p);
    if (!p->watcher) goto fail;
    p->worker = bw_thread_spawn(procsub_eval, p);
    if (!p->worker) goto fail;
    p->next = sh->procsubs; sh->procsubs = p;
    return true;
fail:
    bw_pal_procsub_close(p->pipe);
    atomic_store(&p->finished, true);
    bw_thread_join(p->watcher);
    bw_shell_destroy(p->child);
    bw_cancel_owner_release(p->owner);
    free(p->src); free(p);
    return false;
}
void bw_procsub_cleanup(BwShell *sh, BwActiveProcSub *mark)
{
    while (sh->procsubs != mark) {
        BwActiveProcSub *p = sh->procsubs;
        sh->procsubs = p->next;
        bool cancelled = bw_cancel_is_set(sh->cancel);
        if (cancelled) bw_cancel_trigger(p->cancel);
        if (p->for_read) bw_pal_procsub_close(p->pipe);
        else bw_pal_procsub_finish(p->pipe, !cancelled);
        /* 正常关闭通道交付 EPIPE/EOF，等待子命令完成输出文件与退出清理；
         * 仅父 shell 取消时才取消独立的子令牌。 */
        bw_thread_join(p->worker);
        atomic_store(&p->finished, true);
        bw_thread_join(p->watcher);
        bw_cancel_owner_release(p->owner);
        free(p->src); free(p);
    }
}
static const char *cwd(void *ud) { return ((BwShell *)ud)->cwd; }
static bool home(const char *user, BwStrBuf *out, void *ud)
{
    if (*user) return false;
    const char *v = bw_var_get(ud, "HOME"); return v && bw_sb_append_cstr(out, v);
}
BwExpandHooks bw_hooks(BwShell *sh)
{
    BwExpandHooks h = {0};
    h.get_var = get_var; h.set_var = set_var; h.get_array_all = get_array; h.get_array_keys = get_keys; h.is_assoc_array = is_assoc; h.get_special = special;
    h.run_cmdsub = cmdsub; h.run_procsub = procsub; h.get_cwd = cwd; h.get_home = home; h.userdata = sh;
    h.nounset = sh->opts.nounset; h.noglob = sh->opts.noglob; h.nullglob = sh->opts.nullglob;
    h.dotglob = sh->opts.dotglob; h.globstar = sh->opts.globstar;
    h.nocaseglob = sh->opts.nocaseglob; h.braceexpand = sh->opts.braceexpand;
    return h;
}
bool bw_arithmetic(BwShell *sh, BwSlice expr, int64_t *out)
{
    BwExpandHooks h = bw_hooks(sh);
    char msg[256];
    BwExpandStatus status = bw_expand_arithmetic(expr, &h, out, msg, sizeof(msg));
    if (status == BW_EXP_OK) return true;
    if (status == BW_EXP_ERR_UNBOUND) sh->expansion_fatal = true;
    bw_ctx_printf_fd(sh, 2, "%s\n", msg); return false;
}
bool bw_word(BwShell *sh, const BwWord *word, BwStrBuf *out)
{
    BwExpandHooks h = bw_hooks(sh); char msg[256];
    if (!word) return true;
    BwExpandStatus status = bw_expand_single(word, &h, true, out, msg, sizeof(msg));
    if (status == BW_EXP_OK) return true;
    if (status == BW_EXP_ERR_UNBOUND) sh->expansion_fatal = true;
    bw_ctx_printf_fd(sh, 2, "%s\n", msg); return false;
}

/* 引号只使对应片段按字面匹配，不屏蔽同一词的未引用通配符。 */
bool bw_pattern_word(BwShell *sh, const BwWord *word, BwStrBuf *out, bool regex)
{
    if (!word) return true;
    for (size_t i = 0; i < word->part_count; ++i) {
        BwWordPart *part = &word->parts[i];
        BwWord single = {part, 1, false};
        BwStrBuf value = {0};
        bool quoted = part->kind == BW_PART_SQUOTE || part->kind == BW_PART_DQUOTE ||
            part->kind == BW_PART_DOLLAR_SQUOTE || part->kind == BW_PART_ESCAPED ||
            part->kind == BW_PART_PROCSUB_IN || part->kind == BW_PART_PROCSUB_OUT;
        bool ok = bw_word(sh, &single, &value);
        for (size_t j = 0; ok && j < value.len; ++j) {
            char c = value.data[j];
            if (quoted && strchr(regex ? ".^$[](){}*+?|\\" : "*?[]\\", c))
                ok = bw_sb_push_char(out, '\\');
            if (ok) ok = bw_sb_push_char(out, c);
        }
        bw_sb_destroy(&value);
        if (!ok) return false;
    }
    return true;
}
