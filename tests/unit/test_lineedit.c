#include "lineedit/bw_lineedit.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#undef NDEBUG
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void expect_history(BwHistory *h, size_t index, const char *expected)
{
    size_t len;
    const char *line = bw_history_get(h, index, &len);
    assert(line && len == strlen(expected) && !strcmp(line, expected));
}

static void test_history(void)
{
    BwHistory *h = bw_history_create(3);
    assert(h && !bw_history_len(h));
    assert(bw_history_add(h, "", 0));
    assert(bw_history_add(h, " \t\r\n\v\f", 6));
    assert(!bw_history_len(h));

    char source[] = "first";
    assert(bw_history_add(h, source, 5));
    source[0] = 'x';
    assert(bw_history_add(h, "first", 5));
    assert(bw_history_len(h) == 1);
    expect_history(h, 0, "first");
    assert(bw_history_add(h, "second", 6));
    assert(bw_history_add(h, "first", 5));
    assert(bw_history_len(h) == 3);
    assert(bw_history_add(h, " 中文😀 ", strlen(" 中文😀 ")));
    assert(bw_history_len(h) == 3);
    expect_history(h, 0, "second");
    expect_history(h, 1, "first");
    expect_history(h, 2, " 中文😀 ");
    size_t len = 99;
    assert(!bw_history_get(h, 3, &len) && !len);
    bw_history_clear(h);
    assert(!bw_history_len(h));
    assert(bw_history_add(h, "again", 5));
    expect_history(h, 0, "again");
    bw_history_destroy(h);

    h = bw_history_create(0);
    assert(h);
    for (size_t i = 0; i < 501; i++) {
        assert(bw_history_add(h, i % 2 ? "a" : "b", 1));
    }
    assert(bw_history_len(h) == 500);
    expect_history(h, 0, "a");
    expect_history(h, 499, "b");
    bw_history_destroy(h);
    assert(!bw_history_create(SIZE_MAX));

    h = bw_history_create(1);
    assert(h && bw_history_add(h, "a", 1) && bw_history_add(h, "b", 1));
    assert(bw_history_len(h) == 1);
    expect_history(h, 0, "b");
    bw_history_destroy(h);
}

static void test_prompt(void)
{
    BwStrBuf out;
    bw_sb_init(&out);
    BwPromptCtx ctx = {"C:\\work\\项目", "user", "host.example.org", 2};
    assert(bw_prompt_render("\\[\x1b[32m\\]\\u@\\h \\w (\\W)\\[\x1b[0m\\]\\n\\$ \\\\", &ctx, &out));
    assert(!strcmp(out.data, "\x1b[32muser@host C:\\work\\项目 (项目)\x1b[0m\n$ \\"));
    ctx.cwd = "C:\\";
    assert(bw_prompt_render("\\W", &ctx, &out) && !strcmp(out.data, "C:\\"));
    ctx.cwd = "/";
    assert(bw_prompt_render("\\W", &ctx, &out) && !strcmp(out.data, "/"));
    ctx.cwd = "/one/two/";
    assert(bw_prompt_render("\\W", &ctx, &out) && !strcmp(out.data, "two"));
    ctx.cwd = "\\\\server\\share\\folder";
    assert(bw_prompt_render("\\W", &ctx, &out) && !strcmp(out.data, "folder"));
    assert(bw_prompt_render("\\q\\", &ctx, &out) && !strcmp(out.data, "\\q\\"));
    assert(bw_prompt_render("\\\\", &ctx, &out) && !strcmp(out.data, "\\"));
    assert(bw_prompt_render("\\[\\]", &ctx, &out) && !strcmp(out.data, ""));
    bw_sb_destroy(&out);
}

typedef struct {
    BwFd *fd;
    const char *data;
    size_t len;
    BwCancelToken *cancel;
} Writer;

static void writer(void *arg)
{
    Writer *w = arg;
    assert(bw_fd_write(w->fd, w->data, w->len, NULL) == (ptrdiff_t)w->len);
    if (w->cancel) bw_cancel_trigger(w->cancel);
    bw_fd_release(w->fd);
}

static void test_stream(void)
{
    BwFd *r, *w, *prompt_r, *prompt_w;
    assert(bw_fd_pipe(&r, &w, NULL));
    assert(bw_fd_pipe(&prompt_r, &prompt_w, NULL));
    BwHistory *h = bw_history_create(10);
    BwStrBuf out;
    bw_sb_init(&out);
    assert(h);

    /* 同次写入多行，验证不丢失换行之后的任何字节。 */
    const char source[] = "中文😀\r\n\n\r\r\nlast\r";
    assert(bw_fd_write(w, source, sizeof(source) - 1, NULL) == (ptrdiff_t)(sizeof(source) - 1));
    bw_fd_release(w);
    assert(bw_lineedit_read(NULL, r, prompt_w, "prompt> ", h, NULL, &out) == BW_LINE_OK);
    assert(!strcmp(out.data, "中文😀"));
    assert(bw_lineedit_read(NULL, r, NULL, NULL, h, NULL, &out) == BW_LINE_OK && !out.len);
    assert(bw_lineedit_read(NULL, r, NULL, NULL, h, NULL, &out) == BW_LINE_OK && !strcmp(out.data, "\r"));
    assert(bw_lineedit_read(NULL, r, NULL, NULL, h, NULL, &out) == BW_LINE_OK && !strcmp(out.data, "last\r"));
    assert(bw_lineedit_read(NULL, r, NULL, NULL, h, NULL, &out) == BW_LINE_EOF && !out.len);
    assert(!bw_history_len(h));
    bw_fd_release(r);
    bw_fd_release(prompt_w);
    char ch;
    assert(bw_fd_read(prompt_r, &ch, 1, NULL) == 0);
    bw_fd_release(prompt_r);
    bw_history_destroy(h);

    size_t len = 128 * 1024;
    char *data = malloc(len + 4);
    assert(data && bw_fd_pipe(&r, &w, NULL));
    memset(data, 'x', len);
    memcpy(data + len, "\nend", 4);
    Writer args = {w, data, len + 4, NULL};
    BwThread *thread = bw_thread_spawn(writer, &args);
    assert(thread);
    assert(bw_lineedit_read(NULL, r, NULL, NULL, NULL, NULL, &out) == BW_LINE_OK);
    assert(out.len == len && !memcmp(out.data, data, len));
    assert(bw_lineedit_read(NULL, r, NULL, NULL, NULL, NULL, &out) == BW_LINE_OK && !strcmp(out.data, "end"));
    assert(bw_lineedit_read(NULL, r, NULL, NULL, NULL, NULL, &out) == BW_LINE_EOF && !out.len);
    bw_thread_join(thread);
    bw_fd_release(r);
    free(data);
    bw_sb_destroy(&out);
}

static void test_cancel(void)
{
    BwFd *r, *w;
    BwStrBuf out;
    bw_sb_init(&out);
    BwCancelToken *cancel = bw_cancel_create();
    assert(cancel && bw_fd_pipe(&r, &w, NULL));
    assert(bw_sb_append_cstr(&out, "stale"));
    bw_cancel_trigger(cancel);
    assert(bw_lineedit_read(NULL, r, NULL, NULL, NULL, cancel, &out) == BW_LINE_INTERRUPTED && !out.len);
    assert(bw_cancel_is_set(cancel));
    bw_cancel_reset(cancel);
    assert(bw_fd_write(w, "next\n", 5, NULL) == 5);
    assert(bw_lineedit_read(NULL, r, NULL, NULL, NULL, cancel, &out) == BW_LINE_OK && !strcmp(out.data, "next"));
    bw_fd_release(w);
    assert(bw_lineedit_read(NULL, r, NULL, NULL, NULL, cancel, &out) == BW_LINE_EOF);
    bw_fd_release(r);

    /* 长于管道容量的未完成行在读取期间触发取消，不能返回半行。 */
    size_t len = 128 * 1024;
    char *data = malloc(len);
    assert(data && bw_fd_pipe(&r, &w, NULL));
    memset(data, 'x', len);
    Writer args = {w, data, len, cancel};
    BwThread *thread = bw_thread_spawn(writer, &args);
    assert(thread);
    assert(bw_lineedit_read(NULL, r, NULL, NULL, NULL, cancel, &out) == BW_LINE_INTERRUPTED && !out.len);
    bw_thread_join(thread);
    bw_fd_release(r);
    free(data);

    bw_cancel_reset(cancel);
    assert(bw_cancel_register_thread(cancel));
    bw_cancel_unregister_thread(cancel);
    assert(bw_lineedit_read(NULL, NULL, NULL, NULL, NULL, cancel, &out) == BW_LINE_ERROR);
    bw_cancel_destroy(cancel);
    bw_sb_destroy(&out);
}

int main(void)
{
    test_history();
    test_prompt();
    test_stream();
    test_cancel();
    return 0;
}
