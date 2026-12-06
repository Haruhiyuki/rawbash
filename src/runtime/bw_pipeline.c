#include "runtime/bw_internal.h"
#include <stdio.h>

typedef struct {
    BwShell *sh;
    const BwNode *node;
    bool suppressed;
    BwExecResult result;
    BwThread *thread;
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
        BwFd *r = NULL, *w = NULL;
        bool last = i + 1 == n;
        if (!last && !bw_fd_pipe(&r, &w, NULL)) { ok = false; break; }
        if (last && lastpipe) {
            saved = bw_fd_retain(sh->fds[0]);
            bw_ctx_set_fd(sh, 0, input); bw_fd_release(input); input = NULL;
            s->result = bw_shell_exec_node(sh, node->as.pipeline.cmds[i], true);
            bw_ctx_set_fd(sh, 0, saved); bw_fd_release(saved);
            continue;
        }
        s->sh = bw_shell_clone_subshell(sh, node->as.pipeline.cmds[i]->kind != BW_NODE_SUBSHELL);
        if (!s->sh) { bw_fd_release(r); bw_fd_release(w); ok = false; break; }
        if (input) bw_ctx_set_fd(s->sh, 0, input);
        if (w) bw_ctx_set_fd(s->sh, 1, w);
        bw_fd_release(input); input = r; bw_fd_release(w);
        s->node = node->as.pipeline.cmds[i]; s->suppressed = true;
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
    BwBackground *next;
};
void bw_bg_notify(BwShell *sh, uint32_t pid)
{
    if (!sh->bg_notify) return;
    (void)bw_fd_write(sh->bg_notify, &pid, sizeof(pid), NULL);
    bw_fd_release(sh->bg_notify); sh->bg_notify = NULL;
}
bool bw_start_background(BwShell *sh, const BwNode *node)
{
    BwBackground *b = calloc(1, sizeof(*b));
    if (!b) return false;
    BwFd *notify = NULL;
    b->ast = bw_ast_persist(node);
    b->stage.sh = bw_shell_clone_subshell(sh, node->kind != BW_NODE_SUBSHELL);
    if (!b->ast || !b->stage.sh) goto fail;
    b->stage.node = bw_ast_root(b->ast);
    b->stage.suppressed = true;
    if (node->kind == BW_NODE_SIMPLE && !bw_fd_pipe(&notify, &b->stage.sh->bg_notify, NULL)) goto fail;
    b->stage.thread = bw_thread_spawn(stage_worker, &b->stage);
    if (!b->stage.thread) goto fail;
    b->next = sh->background; sh->background = b;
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
    free(b); return false;
}
void bw_wait_background(BwShell *sh)
{
    if (sh->background && sh->own_job) bw_cancel_trigger(sh->cancel);
    while (sh->background) {
        BwBackground *b = sh->background; sh->background = b->next;
        bw_thread_join(b->stage.thread); bw_ast_release(b->ast); free(b);
    }
}
