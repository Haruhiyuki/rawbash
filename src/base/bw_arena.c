#include "base/bw_arena.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct BwArenaBlock {
    BwArenaBlock *next;
    size_t cap;
    size_t used;
};

static BwArenaBlock *block_create(size_t cap)
{
    BwArenaBlock *b;
    if (cap > SIZE_MAX - sizeof(*b)) {
        return NULL;
    }
    b = malloc(sizeof(*b) + cap);
    if (b != NULL) {
        b->next = NULL;
        b->cap = cap;
        b->used = 0;
    }
    return b;
}

static void *block_alloc(BwArenaBlock *b, size_t size, size_t align)
{
    unsigned char *p = (unsigned char *)(b + 1) + b->used;
    size_t rem = (size_t)((uintptr_t)p % align);
    size_t pad = rem == 0 ? 0 : align - rem;
    size_t available = b->cap - b->used;
    if (pad > available || size > available - pad) {
        return NULL;
    }
    b->used += pad + size;
    return p + pad;
}

void bw_arena_init(BwArena *a, size_t initial_block_size)
{
    a->first = NULL;
    a->current = NULL;
    a->block_size = initial_block_size == 0 ? 4096 : initial_block_size;
}

void *bw_arena_alloc(BwArena *a, size_t size, size_t align)
{
    BwArenaBlock *b;
    void *p;
    size_t required;
    if (align == 0) {
        return NULL;
    }
    if (size == 0) {
        size = 1;
    }
    if (size > SIZE_MAX - (align - 1)) {
        return NULL;
    }
    required = size + align - 1;

    if (a->first == NULL) {
        a->first = block_create(a->block_size);
        if (a->first == NULL) {
            return NULL;
        }
        a->current = a->first;
    }
    if (size <= a->block_size) {
        p = block_alloc(a->current, size, align);
        if (p != NULL) {
            return p;
        }
    }

    b = block_create(required > a->block_size ? required : a->block_size);
    if (b == NULL) {
        return NULL;
    }
    p = block_alloc(b, size, align);
    if (p == NULL) {
        free(b);
        return NULL;
    }
    /* 独立的大块不占用当前常规块剩余空间。 */
    b->next = a->first->next;
    a->first->next = b;
    if (required <= a->block_size) {
        a->current = b;
    }
    return p;
}

char *bw_arena_strndup(BwArena *a, const char *s, size_t len)
{
    char *copy;
    if (len == SIZE_MAX) {
        return NULL;
    }
    copy = bw_arena_alloc(a, len + 1, 1);
    if (copy != NULL) {
        if (len != 0) {
            memcpy(copy, s, len);
        }
        copy[len] = '\0';
    }
    return copy;
}

void bw_arena_reset(BwArena *a)
{
    BwArenaBlock *b;
    if (a->first == NULL) {
        return;
    }
    b = a->first->next;
    while (b != NULL) {
        BwArenaBlock *next = b->next;
        free(b);
        b = next;
    }
    a->first->next = NULL;
    a->first->used = 0;
    a->current = a->first;
}

void bw_arena_destroy(BwArena *a)
{
    bw_arena_reset(a);
    free(a->first);
    a->first = NULL;
    a->current = NULL;
}
