#include "runtime/bw_internal.h"
#include <stdio.h>

struct BwHere {
    BwThread *thread;
    BwFd *write;
    BwCancelToken *cancel;
    BwCancelOwner *owner;
    BwStrBuf body;
    BwHere *next;
};
static void here_writer(void *ud)
{
    BwHere *h = ud;
    bool reg = bw_cancel_register_thread(h->cancel);
    size_t off = 0;
    while (off < h->body.len) {
        ptrdiff_t n = bw_fd_write(h->write, h->body.data + off, h->body.len - off, NULL);
        if (n <= 0) break;
        off += (size_t)n;
    }
    bw_fd_release(h->write);
    if (reg) bw_cancel_unregister_thread(h->cancel);
}
void bw_finish_here(BwHere *h)
{
    while (h) {
        BwHere *next = h->next;
        bw_thread_join(h->thread);
        bw_cancel_owner_release(h->owner);
        bw_sb_destroy(&h->body); free(h); h = next;
    }
}
void bw_keep_here(BwShell *sh, BwHere *h)
{
    if (!h) return;
    BwHere *tail = h;
    while (tail->next) tail = tail->next;
    tail->next = sh->persistent_here; sh->persistent_here = h;
}
static bool here(BwShell *sh, const BwRedir *r, int fd, BwHere **head)
{
    BwHere *h = calloc(1, sizeof(*h));
    if (!h) return false;
    BwExpandHooks hooks = bw_hooks(sh);
    char error[256];
    bool ok = r->kind == BW_REDIR_HERESTRING ?
        bw_word(sh, r->target, &h->body) && bw_sb_push_char(&h->body, '\n') :
        bw_expand_heredoc(r->heredoc_body, &hooks, &h->body, error, sizeof(error)) == BW_EXP_OK;
    BwFd *read = NULL;
    if (ok) ok = bw_fd_pipe(&read, &h->write, NULL);
    if (ok) {
        h->cancel = sh->cancel;
        h->owner = bw_cancel_owner_retain(sh->cancel_owner);
        h->thread = bw_thread_spawn(here_writer, h);
        ok = h->thread != NULL;
    }
    if (!ok) {
        bw_fd_release(read); bw_fd_release(h->write); bw_cancel_owner_release(h->owner);
        bw_sb_destroy(&h->body); free(h); return false;
    }
    bw_ctx_set_fd(sh, fd, read); bw_fd_release(read);
    h->next = *head; *head = h;
    return true;
}
bool bw_apply_redirs(BwShell *sh, const BwNode *node, BwHere **writers)
{
    for (size_t i = 0; i < node->redir_count; ++i) {
        const BwRedir *r = &node->redirs[i];
        int fd = r->fd;
        if (fd == -1) {
            switch (r->kind) {
            case BW_REDIR_IN: case BW_REDIR_RDWR: case BW_REDIR_DUP_IN:
            case BW_REDIR_HEREDOC: case BW_REDIR_HEREDOC_STRIP: case BW_REDIR_HERESTRING:
                fd = 0; break;
            default: fd = 1; break;
            }
        }
        if (fd < 0 || fd >= BW_MAX_FDS) goto error;
        if (r->kind == BW_REDIR_HEREDOC || r->kind == BW_REDIR_HEREDOC_STRIP || r->kind == BW_REDIR_HERESTRING) {
            if (!here(sh, r, fd, writers)) goto error;
            continue;
        }
        BwStrBuf target = {0}; BwExpandHooks h = bw_hooks(sh); char msg[256];
        if (bw_expand_redir(r->target, &h, &target, msg, sizeof(msg)) != BW_EXP_OK) {
            bw_ctx_printf_fd(sh, 2, "%s\n", msg); bw_sb_destroy(&target); return false;
        }
        const char *path = bw_text(&target);
        /* 展开器返回 NUL，交由 PAL 的精确空设备分支打开，避免长路径前缀屏蔽设备语义。 */
        if (!strcmp(path, "NUL")) path = "/dev/null";
        bool ok = true;
        if (r->kind == BW_REDIR_DUP_IN || r->kind == BW_REDIR_DUP_OUT) {
            if (!strcmp(path, "-")) bw_ctx_set_fd(sh, fd, NULL);
            else {
                char *end; long n = strtol(path, &end, 10);
                if (!*path || *end || n < 0 || n >= BW_MAX_FDS || !bw_ctx_get_fd(sh, (int)n)) ok = false;
                else bw_ctx_set_fd(sh, fd, bw_ctx_get_fd(sh, (int)n));
            }
        } else {
            BwOpenMode mode = BW_OPEN_WRITE_TRUNC;
            if (r->kind == BW_REDIR_IN) mode = BW_OPEN_READ;
            else if (r->kind == BW_REDIR_APPEND || r->kind == BW_REDIR_BOTH_APPEND) mode = BW_OPEN_WRITE_APPEND;
            else if (r->kind == BW_REDIR_RDWR) mode = BW_OPEN_RDWR;
            BwStat st;
            if (sh->opts.noclobber && (r->kind == BW_REDIR_OUT || r->kind == BW_REDIR_BOTH) &&
                bw_pal_stat(sh->cwd, path, true, &st) && st.is_regular) ok = false;
            BwFd *f = ok ? bw_fd_open(sh->cwd, path, mode, NULL) : NULL;
            if (!f) ok = false;
            else {
                bw_ctx_set_fd(sh, fd, f);
                if (r->kind == BW_REDIR_BOTH || r->kind == BW_REDIR_BOTH_APPEND) bw_ctx_set_fd(sh, 2, f);
                bw_fd_release(f);
            }
        }
        bw_sb_destroy(&target);
        if (!ok) goto error;
    }
    return true;
error:
    bw_ctx_printf_fd(sh, 2, "重定向失败\n"); return false;
}
