#ifndef BW_BUILTINS_H
#define BW_BUILTINS_H
#include "runtime/bw_runtime.h"
BwBuiltinFn bw_builtins_lookup(const char *name, size_t len);
typedef bool (*BwBuiltinNameIterFn)(const char *name, void *ud);
void bw_builtins_iter(BwBuiltinNameIterFn cb, void *ud);
/* 同时用于 set 与标准命令行选项。 */
bool bw_builtin_set_option(BwShell *, const char *, bool);
bool bw_builtin_set_short(BwShell *, char, bool);
#endif
