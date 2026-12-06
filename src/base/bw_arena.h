#ifndef BW_ARENA_H
#define BW_ARENA_H

#include <stddef.h>

typedef struct BwArenaBlock BwArenaBlock;
typedef struct BwArena BwArena;

struct BwArena {
    BwArenaBlock *first;
    BwArenaBlock *current;
    size_t block_size;
};

void bw_arena_init(BwArena *a, size_t initial_block_size);
/* align 必须非零；分配失败返回 NULL。零字节请求至少占用一个字节。 */
void *bw_arena_alloc(BwArena *a, size_t size, size_t align);
char *bw_arena_strndup(BwArena *a, const char *s, size_t len);
void bw_arena_reset(BwArena *a);
void bw_arena_destroy(BwArena *a);

#endif
