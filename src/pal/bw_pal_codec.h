#ifndef BW_PAL_CODEC_H
#define BW_PAL_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "base/bw_strbuf.h"

typedef struct { const char *name; size_t name_len; const char *value; size_t value_len; } BwEnvKV;
typedef enum {
    BW_CODEC_OK = 0, BW_CODEC_ERR_INVALID, BW_CODEC_ERR_TOO_LONG,
    BW_CODEC_ERR_UNSAFE_BATCH_CHAR, BW_CODEC_ERR_OOM
} BwCodecStatus;

/* 返回 malloc 分配的缓冲区，长度不含最终 NUL；环境块长度包含双 NUL。 */
BwCodecStatus bw_win_encode_argv_ucrt(const char *const *argv, size_t argc, uint16_t **out_wcmd, size_t *out_wlen);
BwCodecStatus bw_win_encode_cmd_batch(const char *cmd_exe_path, const char *batch_path, const char *const *args, size_t argc, uint16_t **out_wcmd, size_t *out_wlen);
BwCodecStatus bw_win_build_env_block(const BwEnvKV *items, size_t count, uint16_t **out_block, size_t *out_wlen);
BwCodecStatus bw_win_resolve_path(const char *cwd_utf8, const char *path_utf8, bool add_long_prefix, BwStrBuf *out_utf8);
bool bw_is_dev_null_target(const char *path, size_t len);
bool bw_parse_shebang(const char *data, size_t len, BwStrBuf *out_interp, BwStrBuf *out_arg);

#endif
