#ifndef BW_MAP_H
#define BW_MAP_H

#include <stdbool.h>
#include <stddef.h>

typedef void (*BwValDestroyFn)(void *val);
typedef void *(*BwValCloneFn)(const void *val);
typedef struct BwMap BwMap;

BwMap *bw_map_create(size_t initial_cap, BwValDestroyFn destroy_fn);
void bw_map_destroy(BwMap *m);
/* 键由表复制；成功后接管值，失败时仍由调用者负责。NULL 是有效值。 */
bool bw_map_set(BwMap *m, const char *key, size_t key_len, void *val);
void *bw_map_get(const BwMap *m, const char *key, size_t key_len);
bool bw_map_has(const BwMap *m, const char *key, size_t key_len);
bool bw_map_delete(BwMap *m, const char *key, size_t key_len);
size_t bw_map_len(const BwMap *m);
/*
 * clone_fn 为 NULL 时复制表结构并共享值所有权；最后一个持有者负责释放。
 * 非 NULL 时逐个克隆非 NULL 值，返回 NULL 表示克隆失败并回滚。
 * 克隆值必须可由原 destroy_fn 独立释放。共享值本身的修改需调用者同步；
 * 不同表可独立操作，同一个表的并发读写需外部同步。
 */
BwMap *bw_map_clone(const BwMap *m, BwValCloneFn clone_fn);

typedef struct {
    size_t index;
} BwMapIter;

/* index 从 0 开始；修改表会使迭代器失效。输出参数可以为 NULL。 */
bool bw_map_next(const BwMap *m, BwMapIter *it, const char **key, size_t *key_len, void **val);

#endif
