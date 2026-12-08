#include "runtime/bw_internal.h"
#include <stdio.h>
#include <errno.h>

static bool here(BwShell *sh, const BwRedir *r, int fd)
{
    BwStrBuf body = {0};
    BwExpandHooks hooks = bw_hooks(sh);
    char error[256];
    BwExpandStatus status = BW_EXP_OK;
    bool ok;
    if (r->kind == BW_REDIR_HERESTRING)
        ok = bw_word(sh, r->target, &body) && bw_sb_push_char(&body, '\n');
    else {
        status = bw_expand_heredoc(r->heredoc_body, &hooks, &body, error, sizeof(error));
        ok = status == BW_EXP_OK;
        if (!ok) {
            bw_ctx_printf_fd(sh, 2, "%s\n", error);
            if (status == BW_EXP_ERR_UNBOUND) sh->expansion_fatal = true;
        }
    }
    BwFd *read = ok ? bw_fd_temp_readonly(body.data, body.len, NULL) : NULL;
    bw_sb_destroy(&body);
    if (!read) return false;
    bw_ctx_set_fd(sh, fd, read); bw_fd_release(read);
    return true;
}
static void save_fd(BwShell *sh, int fd, BwFd **saved, bool *changed)
{
    if (!changed[fd]) { saved[fd] = bw_fd_retain(sh->fds[fd]); changed[fd] = true; }
}
#ifdef _WIN32
/* -1 表示普通路径，BW_MAX_FDS 表示数字合法但超出 FD 表范围。 */
static int redir_alias_fd(const char *path)
{
    if (!strcmp(path, "/dev/stdin")) return 0;
    if (!strcmp(path, "/dev/stdout")) return 1;
    if (!strcmp(path, "/dev/stderr")) return 2;
    if (strncmp(path, "/dev/fd/", 8)) return -1;
    path += 8;
    if (!*path) return -1;
    int fd = 0;
    for (; *path; ++path) {
        if (*path < '0' || *path > '9') return -1;
        /* 饱和后继续验证剩余字符，避免溢出及误判近似路径。 */
        if (fd < BW_MAX_FDS) {
            fd = fd * 10 + (*path - '0');
            if (fd >= BW_MAX_FDS) fd = BW_MAX_FDS;
        }
    }
    return fd;
}
#endif
bool bw_apply_redirs(BwShell *sh, const BwNode *node, BwFd **saved, bool *changed)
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
        save_fd(sh, fd, saved, changed);
        if (r->kind == BW_REDIR_BOTH || r->kind == BW_REDIR_BOTH_APPEND)
            save_fd(sh, 2, saved, changed);
        if (r->kind == BW_REDIR_HEREDOC || r->kind == BW_REDIR_HEREDOC_STRIP || r->kind == BW_REDIR_HERESTRING) {
            if (!here(sh, r, fd)) goto error;
            continue;
        }
        BwStrBuf target = {0}; BwExpandHooks h = bw_hooks(sh); char msg[256];
        BwExpandStatus status = bw_expand_redir(r->target, &h, &target, msg, sizeof(msg));
        if (status != BW_EXP_OK) {
            if (status == BW_EXP_ERR_UNBOUND) sh->expansion_fatal = true;
            bw_ctx_printf_fd(sh, 2, "%s\n", msg); bw_sb_destroy(&target); return false;
        }
        if (bw_cancel_is_set(sh->cancel)) { bw_sb_destroy(&target); return false; }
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
            if (sh->opts.noclobber && (r->kind == BW_REDIR_OUT || r->kind == BW_REDIR_BOTH))
                mode = BW_OPEN_WRITE_EXCL;
            int err=0;
            BwFd *f;
#ifdef _WIN32
            int src_fd = redir_alias_fd(path);
            if (src_fd >= 0) {
                f = bw_fd_retain(bw_ctx_get_fd(sh, src_fd));
                if (!f) err = EBADF;
            } else
#endif
            {
                f = bw_fd_open(sh->cwd, path, mode, &err);
            }
            if (!f) {
                bw_ctx_printf_fd(sh,2,"%s: %s\n",path,strerror(err?err:EIO));
                bw_sb_destroy(&target);
                return false;
            } else {
                bw_ctx_set_fd(sh, fd, f);
                if (r->kind == BW_REDIR_BOTH || r->kind == BW_REDIR_BOTH_APPEND) bw_ctx_set_fd(sh, 2, f);
                bw_fd_release(f);
            }
        }
        bw_sb_destroy(&target);
        if (!ok) goto error;
    }
    /* |& 的隐式 2>&1 必须在显式重定向之后执行。 */
    if (node->pipe_stderr) {
        save_fd(sh, 2, saved, changed);
        if (!bw_ctx_get_fd(sh, 1)) goto error;
        bw_ctx_set_fd(sh, 2, bw_ctx_get_fd(sh, 1));
    }
    return true;
error:
    if (!sh->expansion_fatal) bw_ctx_printf_fd(sh, 2, "redirection failed\n");
    return false;
}
