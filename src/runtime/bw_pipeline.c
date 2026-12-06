#include "runtime/bw_internal.h"
#include <stdio.h>
#include <stdatomic.h>

typedef struct {
    BwShell *sh;
    const BwNode *node;
    bool suppressed;
    BwExecResult result;
    BwThread *thread;
    atomic_bool done;
} Stage;
static void stage_worker(void *ud)
{
    Stage *s = ud;
    bool reg = bw_cancel_register_thread(s->sh->cancel);
    s->result = bw_shell_exec_node(s->sh, s->node, s->suppressed);
    bw_bg_notify(s->sh, 0);
    bw_shell_run_exit_trap(s->sh);
    if (reg) bw_cancel_unregister_thread(s->sh->cancel);
    bw_shell_destroy(s->sh); s->sh = NULL;
    atomic_store_explicit(&s->done, true, memory_order_release);
}
void bw_record_pipeline(BwShell *sh, const int *statuses, size_t count)
{
    bw_var_unset(sh, "PIPESTATUS");
    bw_var_set_attr(sh, "PIPESTATUS", BW_VAR_INDEXED_ARRAY, true);
    for (size_t i = 0; i < count; ++i) {
        char buf[16]; snprintf(buf, sizeof(buf), "%d", statuses[i]);
        bw_var_array_append(sh, "PIPESTATUS", buf);
    }
}
BwExecResult bw_pipeline(BwShell *sh, const BwNode *node, bool suppressed)
{
    size_t n = node->as.pipeline.cmd_count;
    bool negated = node->as.pipeline.negated;
    if (!n) return bw_result(0);
    if (n == 1) {
        BwExecResult r = bw_shell_exec_node(sh, node->as.pipeline.cmds[0], suppressed || negated);
        if (negated && r.flow == BW_FLOW_NORMAL) r.status = !r.status;
        return r;
    }
    Stage *stages = calloc(n, sizeof(*stages));
    int *statuses = calloc(n, sizeof(*statuses));
    if (!stages || !statuses) { free(stages); free(statuses); return bw_result(1); }
    bool lastpipe = sh->opts.lastpipe && !sh->opts.interactive;
    BwFd *input = NULL, *saved = NULL;
    bool ok = true;
    for (size_t i = 0; i < n; ++i) {
        Stage *s = &stages[i];
        atomic_init(&s->done, false);
        BwFd *r = NULL, *w = NULL;
        bool last = i + 1 == n;
        if (!last && !bw_fd_pipe(&r, &w, NULL)) { ok = false; break; }
        if (last && lastpipe) {
            saved = bw_fd_retain(sh->fds[0]);
            bw_ctx_set_fd(sh, 0, input); bw_fd_release(input); input = NULL;
            s->result = bw_shell_exec_node(sh, node->as.pipeline.cmds[i], suppressed || negated);
            bw_ctx_set_fd(sh, 0, saved); bw_fd_release(saved);
            continue;
        }
        s->sh = bw_shell_clone_subshell(sh, node->as.pipeline.cmds[i]->kind != BW_NODE_SUBSHELL);
        if (!s->sh) { bw_fd_release(r); bw_fd_release(w); ok = false; break; }
        if (input) bw_ctx_set_fd(s->sh, 0, input);
        if (w) bw_ctx_set_fd(s->sh, 1, w);
        bw_fd_release(input); input = r; bw_fd_release(w);
        s->node = node->as.pipeline.cmds[i]; s->suppressed = !last || suppressed || negated;
        s->thread = bw_thread_spawn(stage_worker, s);
        if (!s->thread) { bw_shell_destroy(s->sh); s->sh = NULL; ok = false; break; }
    }
    bw_fd_release(input);
    if (!ok) bw_cancel_trigger(sh->cancel);
    BwExecResult result = bw_result(ok ? 0 : 1);
    for (size_t i = 0; i < n; ++i) {
        bw_thread_join(stages[i].thread);
        statuses[i] = stages[i].result.status;
        if (stages[i].result.flow == BW_FLOW_CANCELLED) result = stages[i].result;
    }
    if (ok && result.flow == BW_FLOW_NORMAL) {
        result.status = statuses[n - 1];
        if (sh->opts.pipefail)
            for (size_t i = n; i > 0; --i) if (statuses[i-1]) { result.status = statuses[i-1]; break; }
        if (lastpipe && stages[n-1].result.flow != BW_FLOW_NORMAL) result = stages[n-1].result;
        if (negated && result.flow == BW_FLOW_NORMAL) result.status = !result.status;
    }
    bw_record_pipeline(sh, statuses, n);
    free(statuses); free(stages); return result;
}

struct BwBackground {
    Stage stage;
    BwPersistentAst *ast;
    BwCancelOwner *owner;
    BwCancelToken *cancel;
    BwBackground *next;
};
struct BwBackgroundTable {
    atomic_uint refs;
    atomic_bool locked;
    bool closing;
    BwBackground *head;
};
BwBackgroundTable *bw_background_create(void)
{
    BwBackgroundTable *t = calloc(1, sizeof(*t));
    if (t) { atomic_init(&t->locked, false); atomic_init(&t->refs, 1); }
    return t;
}
BwBackgroundTable *bw_background_retain(BwBackgroundTable *t)
{
    if (t) atomic_fetch_add_explicit(&t->refs, 1, memory_order_relaxed);
    return t;
}
void bw_background_release(BwBackgroundTable *t)
{
    if (t && atomic_fetch_sub_explicit(&t->refs, 1, memory_order_acq_rel) == 1) free(t);
}
static void lock(BwBackgroundTable *t)
{
    while (atomic_exchange_explicit(&t->locked, true, memory_order_acquire)) {}
}
static void unlock(BwBackgroundTable *t) { atomic_store_explicit(&t->locked, false, memory_order_release); }
static void free_background(BwBackground *b)
{
    bw_thread_join(b->stage.thread);
    bw_ast_release(b->ast);
    bw_cancel_owner_release(b->owner);
    free(b);
}
void bw_reap_background(BwShell *sh)
{
    BwBackgroundTable *t = sh->background;
    if (!t) return;
    lock(t);
    BwBackground *completed = NULL;
    BwBackground **slot = &t->head;
    while (*slot) {
        BwBackground *b = *slot;
        if (atomic_load_explicit(&b->stage.done, memory_order_acquire)) {
            *slot = b->next; b->next = completed; completed = b;
        } else slot = &b->next;
    }
    unlock(t);
    while (completed) {
        BwBackground *next = completed->next;
        free_background(completed); completed = next;
    }
}
void bw_bg_notify(BwShell *sh, uint32_t pid)
{
    if (!sh->bg_notify) return;
    (void)bw_fd_write(sh->bg_notify, &pid, sizeof(pid), NULL);
    bw_fd_release(sh->bg_notify); sh->bg_notify = NULL;
}
static bool redirects_input(const BwNode *node)
{
    for (size_t i = 0; i < node->redir_count; ++i) {
        const BwRedir *r = &node->redirs[i];
        if (r->fd == 0) return true;
        if (r->fd == -1 && (r->kind == BW_REDIR_IN || r->kind == BW_REDIR_RDWR ||
            r->kind == BW_REDIR_DUP_IN || r->kind == BW_REDIR_HEREDOC ||
            r->kind == BW_REDIR_HEREDOC_STRIP || r->kind == BW_REDIR_HERESTRING)) return true;
    }
    return false;
}
static bool may_substitute(const BwWord *w)
{
    if (!w) return false;
    for (size_t i = 0; i < w->part_count; ++i) {
        const BwWordPart *p = &w->parts[i];
        if (p->kind == BW_PART_CMDSUB || p->kind == BW_PART_ARITH) return true;
        if (p->kind == BW_PART_DQUOTE && may_substitute(p->quoted)) return true;
        if (p->kind == BW_PART_PARAM && (may_substitute(p->param.subscript) ||
            may_substitute(p->param.arg_word) || may_substitute(p->param.replacement) ||
            may_substitute(p->param.offset) || may_substitute(p->param.len))) return true;
    }
    return false;
}
static bool can_notify_pid(const BwNode *node)
{
    /* 避免为等待 PID 而同步进入可能阻塞的重定向或命令替换。 */
    if (node->kind != BW_NODE_SIMPLE || node->redir_count || node->as.simple.assignment_count) return false;
    for (size_t i = 0; i < node->as.simple.word_count; ++i)
        if (may_substitute(node->as.simple.words[i])) return false;
    return true;
}
bool bw_start_background(BwShell *sh, const BwNode *node)
{
    bw_reap_background(sh);
    BwBackground *b = calloc(1, sizeof(*b));
    if (!b) return false;
    BwFd *notify = NULL;
    b->ast = bw_ast_persist(node);
    b->stage.sh = bw_shell_clone_subshell(sh, node->kind != BW_NODE_SUBSHELL);
    if (!b->ast || !b->stage.sh) goto fail;
    atomic_init(&b->stage.done, false);
    bw_shell_set_cancel_token(b->stage.sh, NULL);
    if (b->stage.sh->cancel == sh->cancel) goto fail;
    b->cancel = b->stage.sh->cancel;
    b->owner = bw_cancel_owner_retain(b->stage.sh->cancel_owner);
    if (!sh->opts.interactive && !redirects_input(node)) {
        BwFd *null = bw_fd_open(sh->cwd, "/dev/null", BW_OPEN_READ, NULL);
        if (!null) goto fail;
        bw_ctx_set_fd(b->stage.sh, 0, null); bw_fd_release(null);
    }
    b->stage.node = bw_ast_root(b->ast);
    b->stage.suppressed = true;
    if (can_notify_pid(node) && !bw_fd_pipe(&notify, &b->stage.sh->bg_notify, NULL)) goto fail;
    BwBackgroundTable *t = sh->background;
    lock(t);
    if (t->closing) { unlock(t); goto fail; }
    b->stage.thread = bw_thread_spawn(stage_worker, &b->stage);
    if (!b->stage.thread) { unlock(t); goto fail; }
    b->next = t->head; t->head = b;
    unlock(t);
    /* 后台原生命令反馈真实 PID；纯 shell 线程没有独立的系统 PID。 */
    sh->last_bg_pid = 0;
    if (notify) {
        uint32_t pid = 0;
        size_t off = 0;
        while (off < sizeof(pid)) {
            ptrdiff_t n = bw_fd_read(notify, (char *)&pid + off, sizeof(pid) - off, NULL);
            if (n <= 0) break;
            off += (size_t)n;
        }
        if (off == sizeof(pid)) sh->last_bg_pid = pid;
        bw_fd_release(notify);
    }
    return true;
fail:
    bw_fd_release(notify);
    bw_shell_destroy(b->stage.sh);
    if (b->ast) bw_ast_release(b->ast);
    bw_cancel_owner_release(b->owner);
    free(b); return false;
}
void bw_wait_background(BwShell *sh)
{
    BwBackgroundTable *t = sh->background;
    if (!t) return;
    lock(t);
    t->closing = true;
    BwBackground *head = t->head; t->head = NULL;
    for (BwBackground *b = head; b; b = b->next) bw_cancel_trigger(b->cancel);
    unlock(t);
    while (head) {
        BwBackground *next = head->next;
        free_background(head); head = next;
    }
    /* 表已关闭；仍存活的显式克隆保留引用，禁止再次登记。 */
}
