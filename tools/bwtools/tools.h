#ifndef BWTOOLS_H
#define BWTOOLS_H
#include "pal/bw_pal.h"
#include <inttypes.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name, *cwd;
    BwFd *in, *out, *err;
    bool failed, output_failed;
} Tool;

bool bwtools_bre(const char *s, BwStrBuf *out);
void diagnostic(Tool *t, const char *path, const char *message, int error);
bool emit(Tool *t, const void *data, size_t len);
bool say(Tool *t, const char *s);
/* 帮助文本经虚拟输出流写入。 */
static inline int tool_help(Tool *t, const char *usage) { return say(t, usage) ? 0 : 1; }
BwFd *input(Tool *t, const char *path);
ptrdiff_t read_input(Tool *t, BwFd *fd, const char *path, void *buf, size_t len);
bool separator(char c);
bool join_path(BwStrBuf *out, const char *dir, const char *name);
bool make_directory(Tool *t, const char *path, bool parents);
int tool_cat(Tool *t, int argc, char **argv);
int tool_head(Tool *t, int argc, char **argv);
int tool_tail(Tool *t, int argc, char **argv);
int tool_wc(Tool *t, int argc, char **argv);
int tool_mkdir(Tool *t, int argc, char **argv);
int tool_basename(Tool *t, int argc, char **argv);
int tool_dirname(Tool *t, int argc, char **argv);
int tool_ls(Tool *t, int argc, char **argv);
int tool_rm(Tool *t, int argc, char **argv);
int tool_cp(Tool *t, int argc, char **argv);
int tool_mv(Tool *t, int argc, char **argv);
int tool_touch(Tool *t, int argc, char **argv);
int tool_rmdir(Tool *t, int argc, char **argv);
int tool_realpath(Tool *t, int argc, char **argv);
int tool_mktemp(Tool *t, int argc, char **argv);
int tool_tee(Tool *t, int argc, char **argv);
int tool_tr(Tool *t, int argc, char **argv);
int tool_cut(Tool *t, int argc, char **argv);
int tool_sort(Tool *t, int argc, char **argv);
int tool_uniq(Tool *t, int argc, char **argv);
int tool_seq(Tool *t, int argc, char **argv);
int tool_sleep(Tool *t, int argc, char **argv);
int tool_env(Tool *t, int argc, char **argv);
int tool_grep(Tool *t, int argc, char **argv);
int tool_find(Tool *t, int argc, char **argv);
int tool_xargs(Tool *t, int argc, char **argv);
bool bwtools_xargs_token_budget(size_t count, size_t capacity, size_t bytes, size_t len);
int tool_sed(Tool *t, int argc, char **argv);
int tool_diff(Tool *t, int argc, char **argv);
int tool_awk(Tool *t, int argc, char **argv);
int tool_base64(Tool *t, int argc, char **argv);
int tool_date(Tool *t, int argc, char **argv);
int tool_ln(Tool *t, int argc, char **argv);
int tool_sha256sum(Tool *t, int argc, char **argv);
int tool_stat(Tool *t, int argc, char **argv);
int tool_timeout(Tool *t, int argc, char **argv);
int tool_which(Tool *t, int argc, char **argv);
#endif
