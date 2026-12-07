#include "lineedit/bw_lineedit.h"
#include "lineedit/bw_complete.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#undef NDEBUG
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <utime.h>
#include <time.h>
#endif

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
    assert(bw_history_len(h) == 0);
    bw_history_set_limit(h, 2);
    assert(bw_history_add(h, "a", 1) && bw_history_add(h, "b", 1));
    expect_history(h, 0, "a");
    expect_history(h, 1, "b");
    bw_history_set_limit(h, 0);
    assert(bw_history_len(h) == 0 && bw_history_add(h, "c", 1));
    assert(bw_history_len(h) == 0);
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
    BwPromptCtx ctx = {"C:\\work\\项目", "user", "host.example.org", 2, NULL};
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
    /* 动态字段中的终端控制码必须脱敏，避免目录名或用户名注入 CSI。 */
    BwPromptCtx dirty = {"/tmp/\x1b[2Jdir", "u\x1b[31m", "h\x07.local", 0, NULL};
    assert(bw_prompt_render("\\[\x1b[32m\\]\\u@\\h:\\w\\[\x1b[0m\\]\\$ ", &dirty, &out));
    assert(!strcmp(out.data, "\x1b[32mu?[31m@h?:/tmp/?[2Jdir\x1b[0m$ "));
    ctx.home = "/home/user/";
    ctx.cwd = "/home/user";
    assert(bw_prompt_render("\\w", &ctx, &out) && !strcmp(out.data, "~"));
    ctx.cwd = "/home/user/projects";
    assert(bw_prompt_render("\\w", &ctx, &out) && !strcmp(out.data, "~/projects"));
    ctx.cwd = "/home/username";
    assert(bw_prompt_render("\\w", &ctx, &out) && !strcmp(out.data, "/home/username"));
    ctx.home = "C:/Users/User/";
    ctx.cwd = "c:\\users\\USER\\项目";
    assert(bw_prompt_render("\\w", &ctx, &out) && !strcmp(out.data, "~\\项目"));
    ctx.cwd = "c:\\users\\USER";
    assert(bw_prompt_render("\\w", &ctx, &out) && !strcmp(out.data, "~"));
    ctx.cwd = "c:\\users\\USER2";
    assert(bw_prompt_render("\\w", &ctx, &out) && !strcmp(out.data, "c:\\users\\USER2"));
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
    BwFd *r = NULL, *w = NULL, *prompt_r = NULL, *prompt_w = NULL;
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
    BwConsole *console = bw_console_init(NULL);
    assert(console);
    assert(bw_lineedit_read_ex(console, r, prompt_w, "prompt> ", h, NULL, NULL, &out) == BW_LINE_OK);
    bw_console_destroy(console);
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
    BwFd *r = NULL, *w = NULL;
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


#define K(kind) {BW_KEY_##kind, 0}
#define C(cp) {BW_KEY_CHAR, (cp)}
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void key_expect(const BwKeyEvent *keys, size_t n, BwHistory *h,
                       const BwLineEditOpts *opts, const char *expected)
{
    BwStrBuf out = {0};
    assert(bw_lineedit_run_keys(keys, n, NULL, "$ ", h, opts, &out) == BW_LINE_OK);
    assert(out.data && !strcmp(out.data, expected));
    bw_sb_destroy(&out);
}
#define EXPECT(keys, expected) key_expect(keys, COUNT(keys), NULL, NULL, expected)

static void test_emacs(void)
{
    const BwKeyEvent movement[] = {
        C('b'), C('d'), K(LEFT), C('c'), K(HOME), C('a'), K(RIGHT),
        K(CTRL_F), K(CTRL_B), C('X'), K(END), C('e'), K(CTRL_A),
        K(DELETE), K(CTRL_E), C('!'), K(ENTER)
    };
    EXPECT(movement, "bXcde!");
    const BwKeyEvent delete_keys[] = {
        C('a'), C('b'), C('c'), C('d'), K(LEFT), K(BACKSPACE),
        K(CTRL_H), K(HOME), K(CTRL_D), C('x'), K(ENTER)
    };
    EXPECT(delete_keys, "xd");
    const BwKeyEvent kill[] = {
        C('a'), C(' '), C('b'), C('c'), C(' '), C('d'), K(CTRL_W),
        K(CTRL_LEFT), K(CTRL_K), K(CTRL_U), C('x'), K(CTRL_L), K(ENTER)
    };
    EXPECT(kill, "x");
    const BwKeyEvent word[] = {
        C('a'), C('b'), C(' '), C('c'), C('d'), K(ALT_B),
        C('X'), K(CTRL_LEFT), K(ALT_B), C('Y'), K(ALT_F),
        K(CTRL_RIGHT), C('Z'), K(ENTER)
    };
    EXPECT(word, "Yab XcdZ");
    const BwKeyEvent transpose_keys[] = {
        C('a'), C('c'), K(CTRL_T), C('b'), K(HOME), K(RIGHT),
        K(CTRL_T), K(CTRL_T), K(ENTER)
    };
    EXPECT(transpose_keys, "abc");
    const BwKeyEvent kill_start[] = {
        C('a'), C('b'), C('c'), K(LEFT), K(CTRL_U), C('X'), K(ENTER)
    };
    EXPECT(kill_start, "Xc");
    const BwKeyEvent kill_end[] = {
        C('a'), C('b'), C('c'), K(HOME), K(RIGHT), K(CTRL_K), K(ENTER)
    };
    EXPECT(kill_end, "a");
    const BwKeyEvent kill_word[] = {
        C('a'), C(' '), C('b'), C('-'), C('c'), K(CTRL_W), K(ENTER)
    };
    EXPECT(kill_word, "a ");
    const BwKeyEvent utf8[] = {
        C(0x4e2d), C(0x6587), C(0x1f600), K(LEFT), K(CTRL_H),
        C(0x5b57), K(LEFT), K(CTRL_T), K(END), K(BACKSPACE), K(ENTER)
    };
    EXPECT(utf8, "字中");
    const BwKeyEvent wide_delete[] = {C(0x4e2d), C(0x1f600), C('x'), K(HOME), K(DELETE), K(RIGHT), K(CTRL_D), K(ENTER)};
    EXPECT(wide_delete, "😀");

    BwStrBuf out = {0};
    const BwKeyEvent interrupt[] = {C('x'), K(CTRL_C)};
    const BwKeyEvent eof[] = {K(CTRL_D)};
    assert(bw_lineedit_run_keys(interrupt, COUNT(interrupt), NULL, "", NULL, NULL, &out) == BW_LINE_INTERRUPTED);
    assert(!out.len);
    assert(bw_lineedit_run_keys(eof, COUNT(eof), NULL, "", NULL, NULL, &out) == BW_LINE_EOF);
    assert(!out.len);
    const BwKeyEvent cancel[] = {K(INTERRUPTED)};
    assert(bw_lineedit_run_keys(cancel, COUNT(cancel), NULL, "", NULL, NULL, &out) == BW_LINE_INTERRUPTED);
    bw_sb_destroy(&out);
}

static BwHistory *sample_history(void)
{
    BwHistory *h = bw_history_create(10);
    assert(h);
    assert(bw_history_add(h, "echo old", 8));
    assert(bw_history_add(h, "ls", 2));
    assert(bw_history_add(h, "echo new", 8));
    return h;
}
static void test_history_keys(void)
{
    BwHistory *h = sample_history();
    const BwKeyEvent draft[] = {
        C('x'), C('z'), K(LEFT), K(UP), K(CTRL_P), K(UP), K(UP),
        K(DOWN), K(CTRL_N), K(DOWN), K(DOWN), C('y'), K(ENTER)
    };
    key_expect(draft, COUNT(draft), h, NULL, "xyz");
    bw_history_destroy(h);
    h = sample_history();
    const BwKeyEvent search[] = {
        K(CTRL_R), C('e'), C('c'), C('h'), K(CTRL_R), K(ENTER)
    };
    key_expect(search, COUNT(search), h, NULL, "echo old");
    bw_history_destroy(h);
    h = sample_history();
    const BwKeyEvent search_edit[] = {
        K(CTRL_R), C('l'), C('s'), K(LEFT), C('!'), K(ENTER)
    };
    key_expect(search_edit, COUNT(search_edit), h, NULL, "ls!");
    bw_history_destroy(h);
    h = sample_history();
    const BwKeyEvent search_cancel[] = {
        C('x'), C('z'), K(LEFT), K(CTRL_R), C('e'), K(CTRL_G),
        C('y'), K(CTRL_R), C('l'), K(CTRL_C), K(ENTER)
    };
    key_expect(search_cancel, COUNT(search_cancel), h, NULL, "xyz");
    const BwKeyEvent search_escape[] = {K(CTRL_R), C('l'), K(ESC), K(END), C('!'), K(ENTER)};
    key_expect(search_escape, COUNT(search_escape), h, NULL, "ls!");
    bw_history_destroy(h);
    h = sample_history();
    const BwKeyEvent search_backspace[] = {K(CTRL_R), C('l'), C('x'), K(BACKSPACE), K(RIGHT), K(ENTER)};
    key_expect(search_backspace, COUNT(search_backspace), h, NULL, "ls");
    bw_history_destroy(h);
}

static void test_history_file(void)
{
    BwStrBuf cwd = {0}, dir = {0};
    assert(bw_pal_temp_dir(&cwd));
    assert(bw_pal_mktemp(cwd.data, "rawbash-history-XXXXXX", true, &dir, NULL));
    const char *file = "历史 文件";
    BwStrBuf full = {0};
    assert(bw_pal_resolve_path(cwd.data, dir.data, &full));
    BwHistory *first = bw_history_create(10), *second = bw_history_create(10);
    assert(first && second);
    assert(bw_history_load_file(first, full.data, file));
    BwFd *fd = bw_fd_open_raw(full.data, file, BW_OPEN_WRITE_EXCL, NULL);
    assert(fd);
    const char initial[] = "echo one\r\n \t\n echo two\necho three\necho three";
    assert(bw_fd_write(fd, initial, sizeof(initial) - 1, NULL) == (ptrdiff_t)(sizeof(initial) - 1));
    bw_fd_release(fd);
    assert(bw_history_load_file(first, full.data, file));
    assert(bw_history_load_file(second, full.data, file));
    assert(bw_history_len(first) == 3);
    expect_history(first, 0, "echo one");
    expect_history(first, 2, "echo three");
    const BwKeyEvent up[] = {K(UP), K(ENTER)};
    key_expect(up, COUNT(up), first, NULL, "echo three");
    assert(bw_history_add(first, "new first", 9));
    assert(bw_history_add(first, "new first", 9));
    assert(bw_history_add(second, "new second", 10));
    assert(bw_history_save_file(first, full.data, file, 4));
    assert(bw_history_save_file(second, full.data, file, 4));
    assert(bw_history_save_file(first, full.data, file, 4));
    BwHistory *check = bw_history_create(10);
    assert(check && bw_history_load_file(check, full.data, file));
    assert(bw_history_len(check) == 4);
    expect_history(check, 0, " echo two");
    expect_history(check, 1, "echo three");
    expect_history(check, 2, "new first");
    expect_history(check, 3, "new second");
    assert(bw_history_add(check, "discard me", 10));
    bw_history_clear(check);
    assert(bw_history_add(check, "new after clear", 15));
    assert(bw_history_save_file(check, full.data, file, 2));
    bw_history_clear(first);
    assert(bw_history_load_file(first, full.data, file));
    assert(bw_history_len(first) == 2);
    expect_history(first, 0, "new second");
    expect_history(first, 1, "new after clear");
    assert(bw_history_add(first, "one\ntwo\nthree", 13));
    assert(bw_history_save_file(first, full.data, file, 2));
    bw_history_clear(check);
    assert(bw_history_load_file(check, full.data, file));
    assert(bw_history_len(check) == 2);
    expect_history(check, 0, "two");
    expect_history(check, 1, "three");
#ifndef _WIN32
    BwStrBuf lock = {0};
    assert(bw_sb_append_cstr(&lock, full.data) &&
           bw_sb_append_cstr(&lock, "/历史 文件.rawbash-lock"));
    assert(bw_pal_mkdir(full.data, lock.data, NULL));
    struct utimbuf old = {time(NULL)-20, time(NULL)-20};
    assert(utime(lock.data, &old) == 0);
    assert(bw_history_save_file(first, full.data, file, 2));
    BwStat lock_stat = {0};
    assert(!bw_pal_stat(full.data, lock.data, false, &lock_stat));
    bw_sb_destroy(&lock);
#endif
    assert(bw_history_save_file(check, full.data, file, 0));
    BwStat empty = {0};
    assert(bw_pal_stat(full.data, file, true, &empty) && empty.size == 0);
    bw_history_destroy(first);
    bw_history_destroy(second);
    bw_history_destroy(check);
    assert(bw_pal_unlink(full.data, file, false, NULL));
    assert(bw_pal_rmdir(cwd.data, dir.data, NULL));
    bw_sb_destroy(&cwd);
    bw_sb_destroy(&dir);
    bw_sb_destroy(&full);
}

typedef struct { BwCompKind expected; unsigned calls; const char *last_prefix; } CompletionTest;
static void complete(BwCompKind kind, const char *prefix, size_t n,
                     BwCompAddFn add, void *ctx, void *userdata)
{
    CompletionTest *test = userdata;
    assert(kind == test->expected && strlen(prefix) == n);
    test->calls++;
    if (test->last_prefix) assert(!strcmp(prefix, test->last_prefix));
    if (kind == BW_COMP_COMMAND) {
        assert(add("echo", false, ctx));
        assert(add("printf", false, ctx));
        assert(add("printenv", false, ctx));
        assert(add("printenv", false, ctx));
    } else if (kind == BW_COMP_VAR) {
        assert(add("HOME", false, ctx));
        assert(add("HOST", false, ctx));
        assert(add("HACK;rm", false, ctx));
        assert(add("HACK(x86)", false, ctx));
    } else {
        assert(add("dir", true, ctx));
        assert(add("file name", false, ctx));
        assert(add("file note", false, ctx));
        assert(add("bad\x80\x80\x80\x80\x80", false, ctx));
    }
}
static void capture_keys(const BwKeyEvent *keys, size_t n, const char *prompt,
                         BwHistory *h, const BwLineEditOpts *opts, const char *expected,
                         BwStrBuf *render)
{
    BwFd *r = NULL, *w = NULL;
    assert(bw_fd_pipe(&r, &w, NULL));
    BwStrBuf out = {0};
    assert(bw_lineedit_run_keys(keys, n, w, prompt, h, opts, &out) == BW_LINE_OK);
    assert(!strcmp(out.data, expected));
    bw_fd_release(w);
    char buf[128];
    ptrdiff_t got;
    while ((got = bw_fd_read(r, buf, sizeof(buf), NULL)) > 0)
        assert(bw_sb_append(render, buf, (size_t)got));
    assert(!got);
    bw_fd_release(r);
    bw_sb_destroy(&out);
}
static void test_completion(void)
{
    CompletionTest t = {BW_COMP_COMMAND, 0, "ec"};
    BwLineEditOpts opts = {complete, &t, NULL, false, false, false};
    const BwKeyEvent command[] = {C('e'), C('c'), K(TAB), K(ENTER)};
    key_expect(command, COUNT(command), NULL, &opts, "echo ");
    assert(t.calls == 1);
    const BwKeyEvent pipeline[] = {
        C('x'), C(' '), C('|'), C(' '), C('e'), C('c'), K(TAB), K(ENTER)
    };
    key_expect(pipeline, COUNT(pipeline), NULL, &opts, "x | echo ");
    const BwKeyEvent multi[] = {C('p'), C('r'), K(TAB), K(TAB), K(ENTER)};
    t.last_prefix = NULL;
    BwStrBuf render = {0};
    capture_keys(multi, COUNT(multi), "$ ", NULL, &opts, "print", &render);
    assert(strstr(render.data, "printenv  printf"));
    bw_sb_clear(&render);
    const BwKeyEvent variable[] = {
        C('$'), C('{'), C('H'), C('O'), C('M'), K(TAB), K(ENTER)
    };
    t.expected = BW_COMP_VAR; t.last_prefix = "${HOM";
    key_expect(variable, COUNT(variable), NULL, &opts, "${HOME} ");
    const BwKeyEvent var_multi[] = {C('$'), C('H'), K(TAB), K(TAB), K(ENTER)};
    t.last_prefix = NULL;
    capture_keys(var_multi, COUNT(var_multi), "$ ", NULL, &opts, "$HO", &render);
    assert(strstr(render.data, "$HOME  $HOST"));
    assert(!strstr(render.data, "HACK"));
    const BwKeyEvent var_reject[] = {C('$'), C('H'), C('A'), K(TAB), K(ENTER)};
    key_expect(var_reject, COUNT(var_reject), NULL, &opts, "$HA");
    t.expected = BW_COMP_PATH;
    const BwKeyEvent path[] = {
        C('x'), C(' '), C('f'), C('i'), C('l'), C('e'), C(0x5c), C(' '), C('n'), C('a'), K(TAB), K(ENTER)
    };
    key_expect(path, COUNT(path), NULL, &opts, "x file\\ name ");
    const BwKeyEvent bad_utf8_transpose[] = {
        C('x'), C(' '), C('b'), C('a'), C('d'), K(TAB), K(CTRL_T), K(ENTER)
    };
    BwStrBuf tmp_out = {0};
    assert(bw_lineedit_run_keys(bad_utf8_transpose, COUNT(bad_utf8_transpose), NULL, "$ ", NULL, &opts, &tmp_out) == BW_LINE_OK);
    bw_sb_destroy(&tmp_out);
    const BwKeyEvent path_multi[] = {C('x'), C(' '), C('f'), K(TAB), K(TAB), K(ENTER)};
    bw_sb_clear(&render);
    capture_keys(path_multi, COUNT(path_multi), "$ ", NULL, &opts, "x file\\ n", &render);
    assert(strstr(render.data, "file name  file note"));
    const BwKeyEvent dir[] = {C('x'), C(' '), C('d'), K(TAB), K(ENTER)};
    key_expect(dir, COUNT(dir), NULL, &opts, "x dir/");
    bw_sb_destroy(&render);
}
static void complete_mixed_case(BwCompKind kind, const char *prefix, size_t n,
                                BwCompAddFn add, void *ctx, void *userdata)
{
    (void)prefix; (void)n; (void)userdata;
    if (kind == BW_COMP_COMMAND) {
        assert(add("MyTool", false, ctx));
        assert(add("ProgA", false, ctx));
        assert(add("progB", false, ctx));
        assert(add("FooBar", false, ctx));
        assert(add("FooBaz", false, ctx));
    } else if (kind == BW_COMP_VAR) {
        assert(add("HOME", false, ctx));
    }
}
static void test_case_insensitive_completion(void)
{
    BwLineEditOpts opts = {complete_mixed_case, NULL, NULL, false, true, false};
    const BwKeyEvent command[] = {C('m'), C('y'), C('t'), K(TAB), K(ENTER)};
    key_expect(command, COUNT(command), NULL, &opts, "MyTool ");
    const BwKeyEvent command_multi[] = {C('p'), C('r'), K(TAB), K(TAB), K(ENTER)};
    BwStrBuf render = {0};
    capture_keys(command_multi, COUNT(command_multi), "$ ", NULL, &opts, "prog", &render);
    assert(strstr(render.data, "ProgA  progB"));
    bw_sb_destroy(&render);
    const BwKeyEvent mixed[] = {C('f'), C('O'), K(TAB), K(ENTER)};
    key_expect(mixed, COUNT(mixed), NULL, &opts, "fOoBa");
    const BwKeyEvent variable[] = {C('$'), C('h'), C('o'), K(TAB), K(ENTER)};
    key_expect(variable, COUNT(variable), NULL, &opts, "$ho");
    const BwKeyEvent upper_variable[] = {C('$'), C('H'), C('O'), K(TAB), K(ENTER)};
    key_expect(upper_variable, COUNT(upper_variable), NULL, &opts, "$HOME ");
}

static void complete_path_candidate(BwCompKind kind, const char *prefix, size_t n,
                                    BwCompAddFn add, void *ctx, void *userdata)
{
    (void)prefix; (void)n;
    assert(kind == BW_COMP_PATH);
    const char *candidate = userdata;
    assert(add(candidate, candidate[strlen(candidate) - 1] == '/', ctx));
}

static void expect_completion(const char *input, const char *candidate, bool win,
                              const char *expected)
{
    BwLineEditOpts opts = {complete_path_candidate, (void *)candidate, NULL, false, win, win};
    BwStrBuf line = {0}, listing = {0};
    assert(bw_sb_append_cstr(&line, input));
    size_t cursor = line.len;
    assert(bw_complete_apply(&line, &cursor, &opts, false, 80, &listing));
    assert(!strcmp(line.data, expected) && cursor == line.len);
    bw_sb_destroy(&line);
    bw_sb_destroy(&listing);
}

static void test_path_quoting(void)
{
    expect_completion("x my\\ folder/hel", "my folder/hello.txt", true,
                      "x 'my folder/hello.txt' ");
    expect_completion("x my\\$file", "my$file.txt", true,
                      "x 'my$file.txt' ");
    expect_completion("x my", "my folder/", false, "x my\\ folder/");
    expect_completion("x my\\ folder/hel", "my folder/hello world.txt", false,
                      "x my\\ folder/hello\\ world.txt ");
    expect_completion("x 'my", "my folder/", false, "x 'my folder/");
    expect_completion("x 'my folder/hel", "my folder/hello world.txt", false,
                      "x 'my folder/hello world.txt' ");
    expect_completion("x C:\\my", "C:\\my folder/", true, "x 'C:\\my folder/");
    expect_completion("x 'C:\\my folder\\hel", "C:\\my folder\\hello world.txt", true,
                      "x 'C:\\my folder\\hello world.txt' ");
    expect_completion("x C:\\my", "C:\\my folder\\hello world.txt", true,
                      "x 'C:\\my folder\\hello world.txt' ");
    expect_completion("x \"my", "my $file`(1).txt", false, "x \"my \\$file\\`(1).txt\" ");
    expect_completion("x my", "my friend's.txt", true, "x \"my friend's.txt\" ");
    expect_completion("x 'my", "my friend's.txt", true, "x 'my friend'\\''s.txt' ");
    expect_completion("x 'my", "my friend's/", true, "x 'my friend'\\''s/");
    expect_completion("x 'my friend'\\''s/hel", "my friend's/hello.txt", true,
                      "x 'my friend'\\''s/hello.txt' ");
    expect_completion("x \\$file", "$file name", false, "x \\$file\\ name ");
}
static void test_default_path(void)
{
    BwStrBuf dir = {0}, cwd = {0}, name = {0};
    assert(bw_pal_temp_dir(&cwd));
    assert(bw_pal_mktemp(cwd.data, "bash-win-lineedit-XXXXXX", true, &name, NULL));
    assert(bw_pal_resolve_path(cwd.data, name.data, &dir));
    bw_sb_destroy(&name);
    BwFd *fd = bw_fd_open_raw(dir.data, "中文 name", BW_OPEN_WRITE_EXCL, NULL);
    assert(fd);
    bw_fd_release(fd);
    assert(bw_pal_mkdir(dir.data, "folder", NULL));
    assert(bw_pal_mkdir(dir.data, "my folder", NULL));
    fd = bw_fd_open_raw(dir.data, "my folder/hello world.txt", BW_OPEN_WRITE_EXCL, NULL);
    assert(fd);
    bw_fd_release(fd);
    BwLineEditOpts opts = {NULL, NULL, dir.data, false, false, false};
    const BwKeyEvent k[] = {C('x'), C(' '), C(0x4e2d), K(TAB), K(ENTER)};
    key_expect(k, COUNT(k), NULL, &opts, "x 中文\\ name ");
    const BwKeyEvent folder[] = {C('.'), C('/'), C('f'), K(TAB), K(ENTER)};
    key_expect(folder, COUNT(folder), NULL, &opts, "./folder/");
    const BwKeyEvent nested[] = {C('x'), C(' '), C('m'), C('y'), K(TAB), C('h'), K(TAB), K(ENTER)};
    key_expect(nested, COUNT(nested), NULL, &opts, "x my\\ folder/hello\\ world.txt ");
    opts.backslash_is_sep = true;
    key_expect(nested, COUNT(nested), NULL, &opts, "x 'my folder/hello world.txt' ");
    opts.backslash_is_sep = false;
    assert(bw_pal_unlink(dir.data, "my folder/hello world.txt", false, NULL));
    assert(bw_pal_rmdir(dir.data, "my folder", NULL));
    assert(bw_pal_mkdir(dir.data, "Documents", NULL));
    fd = bw_fd_open_raw(dir.data, "MyAlpha", BW_OPEN_WRITE_EXCL, NULL);
    assert(fd);
    bw_fd_release(fd);
    fd = bw_fd_open_raw(dir.data, "myBeta", BW_OPEN_WRITE_EXCL, NULL);
    assert(fd);
    bw_fd_release(fd);
    const BwKeyEvent doc[] = {C('d'), C('o'), C('c'), K(TAB), K(ENTER)};
    key_expect(doc, COUNT(doc), NULL, &opts, "doc");
    opts.case_insensitive_fs = true;
    key_expect(doc, COUNT(doc), NULL, &opts, "Documents/");
    const BwKeyEvent path_multi[] = {C('x'), C(' '), C('m'), C('y'), K(TAB), K(TAB), K(ENTER)};
    BwStrBuf render = {0};
    capture_keys(path_multi, COUNT(path_multi), "$ ", NULL, &opts, "x my", &render);
    assert(strstr(render.data, "MyAlpha  myBeta"));
    bw_sb_destroy(&render);
    assert(bw_pal_unlink(dir.data, "MyAlpha", false, NULL));
    assert(bw_pal_unlink(dir.data, "myBeta", false, NULL));
    assert(bw_pal_rmdir(dir.data, "Documents", NULL));
    assert(bw_pal_unlink(dir.data, "中文 name", false, NULL));
    assert(bw_pal_rmdir(dir.data, "folder", NULL));
    assert(bw_pal_rmdir(cwd.data, dir.data, NULL));
    bw_sb_destroy(&dir); bw_sb_destroy(&cwd);
}
static void test_render(void)
{
    const BwKeyEvent k[] = {C(0x4e2d), C(0x1f600), K(LEFT), K(CTRL_L), K(ENTER)};
    BwStrBuf render = {0};
    capture_keys(k, COUNT(k), "\x1b[32m提示\x1b[0m$ ", NULL, NULL, "中😀", &render);
    assert(strstr(render.data, "\x1b[32m提示\x1b[0m$ 中😀\r\x1b[8C"));
    assert(strstr(render.data, "\x1b[2J\x1b[H"));
    bw_sb_clear(&render);
    BwHistory *h = sample_history();
    const BwKeyEvent search[] = {K(CTRL_R), C('l'), K(ENTER)};
    capture_keys(search, COUNT(search), "$ ", h, NULL, "ls", &render);
    assert(strstr(render.data, "(reverse-i-search)'l': ls"));
    bw_sb_clear(&render);
    const BwKeyEvent search_fail[] = {K(CTRL_R), C('z'), C('z'), C('z'), K(CTRL_G), K(ENTER)};
    capture_keys(search_fail, COUNT(search_fail), "$ ", h, NULL, "", &render);
    assert(strstr(render.data, "(failed reverse-i-search)'zzz': "));
    bw_history_destroy(h);
    bw_sb_clear(&render);
    char long_prompt[79];
    memset(long_prompt, 'p', 78);
    long_prompt[78] = 0;
    const BwKeyEvent wrapped[] = {C(0x4e2d), C('a'), K(HOME), K(ENTER)};
    capture_keys(wrapped, COUNT(wrapped), long_prompt, NULL, NULL, "中a", &render);
    assert(strstr(render.data, "中\r\na\r\x1b[1A\x1b[78C"));
    bw_sb_destroy(&render);
}

int main(void)
{
    test_history();
    test_prompt();
    test_stream();
    test_cancel();
    test_emacs();
    test_history_keys();
    test_history_file();
    test_completion();
    test_case_insensitive_completion();
    test_path_quoting();
    test_default_path();
    test_render();
    return 0;
}
