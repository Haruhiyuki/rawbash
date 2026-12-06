#include "base/bw_map.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    atomic_size_t refs;
    void *val;
} BwMapValue;

typedef struct {
    char *key;
    size_t key_len;
    uint64_t hash;
    BwMapValue *value;
    bool tombstone;
} BwMapEntry;

struct BwMap {
    BwMapEntry *entries;
    size_t cap;
    size_t len;
    size_t tombstones;
    BwValDestroyFn destroy_fn;
};

static uint64_t hash_key(const char *key, size_t len)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < len; ++i) {
        hash ^= (unsigned char)key[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static BwMapValue *value_create(void *val)
{
    BwMapValue *value;
    if (val == NULL) {
        return NULL;
    }
    value = malloc(sizeof(*value));
    if (value != NULL) {
        atomic_init(&value->refs, 1);
        value->val = val;
    }
    return value;
}

static void value_release(BwMapValue *value, BwValDestroyFn destroy_fn)
{
    if (value != NULL && atomic_fetch_sub(&value->refs, 1) == 1) {
        if (destroy_fn != NULL) {
            destroy_fn(value->val);
        }
        free(value);
    }
}

static void *value_get(const BwMapEntry *entry)
{
    return entry->value == NULL ? NULL : entry->value->val;
}

/* 线性探测：继续越过墓碑查找同名键，并记住首个可复用墓碑。 */
static BwMapEntry *find_entry(BwMapEntry *entries, size_t cap,
                              const char *key, size_t key_len, uint64_t hash)
{
    size_t index = (size_t)hash & (cap - 1);
    BwMapEntry *tomb = NULL;
    for (;;) {
        BwMapEntry *entry = &entries[index];
        if (entry->key != NULL) {
            if (entry->hash == hash && entry->key_len == key_len &&
                (key_len == 0 || memcmp(entry->key, key, key_len) == 0)) {
                return entry;
            }
        } else if (!entry->tombstone) {
            return tomb != NULL ? tomb : entry;
        } else if (tomb == NULL) {
            tomb = entry;
        }
        index = (index + 1) & (cap - 1);
    }
}

static bool rehash(BwMap *m, size_t cap)
{
    BwMapEntry *entries;
    if (cap > SIZE_MAX / sizeof(*entries)) {
        return false;
    }
    entries = calloc(cap, sizeof(*entries));
    if (entries == NULL) {
        return false;
    }
    for (size_t i = 0; i < m->cap; ++i) {
        BwMapEntry *old = &m->entries[i];
        if (old->key != NULL) {
            *find_entry(entries, cap, old->key, old->key_len, old->hash) = *old;
        }
    }
    free(m->entries);
    m->entries = entries;
    m->cap = cap;
    m->tombstones = 0;
    return true;
}

static size_t load_limit(size_t cap)
{
    return cap - cap / 4;
}

BwMap *bw_map_create(size_t initial_cap, BwValDestroyFn destroy_fn)
{
    size_t cap = 8;
    BwMap *m;
    while (cap < initial_cap) {
        if (cap > SIZE_MAX / 2) {
            return NULL;
        }
        cap *= 2;
    }
    m = malloc(sizeof(*m));
    if (m == NULL) {
        return NULL;
    }
    m->entries = NULL;
    m->cap = 0;
    m->len = 0;
    m->tombstones = 0;
    m->destroy_fn = destroy_fn;
    if (!rehash(m, cap)) {
        free(m);
        return NULL;
    }
    return m;
}

void bw_map_destroy(BwMap *m)
{
    if (m == NULL) {
        return;
    }
    for (size_t i = 0; i < m->cap; ++i) {
        BwMapEntry *entry = &m->entries[i];
        if (entry->key != NULL) {
            free(entry->key);
            value_release(entry->value, m->destroy_fn);
        }
    }
    free(m->entries);
    free(m);
}

static bool insert_entry(BwMap *m, const char *key, size_t key_len, uint64_t hash,
                         BwMapValue *value)
{
    BwMapEntry *entry;
    char *copy;
    if (key_len == SIZE_MAX) {
        return false;
    }
    copy = malloc(key_len + 1);
    if (copy == NULL) {
        return false;
    }
    if (key_len != 0) {
        memcpy(copy, key, key_len);
    }
    copy[key_len] = '\0';

    if (m->len + m->tombstones >= load_limit(m->cap)) {
        size_t cap = m->cap;
        /* 墓碑较多时优先同容量重建；活跃项过多才扩容。 */
        if (m->len >= load_limit(cap)) {
            if (cap > SIZE_MAX / 2) {
                free(copy);
                return false;
            }
            cap *= 2;
        }
        if (!rehash(m, cap)) {
            free(copy);
            return false;
        }
    }
    entry = find_entry(m->entries, m->cap, copy, key_len, hash);
    if (entry->tombstone) {
        --m->tombstones;
    }
    entry->key = copy;
    entry->key_len = key_len;
    entry->hash = hash;
    entry->value = value;
    entry->tombstone = false;
    ++m->len;
    return true;
}

bool bw_map_set(BwMap *m, const char *key, size_t key_len, void *val)
{
    uint64_t hash;
    BwMapEntry *entry;
    BwMapValue *value;
    if (key_len == SIZE_MAX) {
        return false;
    }
    hash = hash_key(key, key_len);
    entry = find_entry(m->entries, m->cap, key, key_len, hash);
    if (entry->key != NULL && value_get(entry) == val) {
        return true;
    }
    value = value_create(val);
    if (val != NULL && value == NULL) {
        return false;
    }
    if (entry->key != NULL) {
        BwMapValue *old = entry->value;
        entry->value = value;
        value_release(old, m->destroy_fn);
        return true;
    }
    if (!insert_entry(m, key, key_len, hash, value)) {
        /* 失败时不能销毁调用者尚未交出的值。 */
        free(value);
        return false;
    }
    return true;
}

void *bw_map_get(const BwMap *m, const char *key, size_t key_len)
{
    BwMapEntry *entry = find_entry(m->entries, m->cap, key, key_len, hash_key(key, key_len));
    return entry->key == NULL ? NULL : value_get(entry);
}

bool bw_map_has(const BwMap *m, const char *key, size_t key_len)
{
    return find_entry(m->entries, m->cap, key, key_len, hash_key(key, key_len))->key != NULL;
}

bool bw_map_delete(BwMap *m, const char *key, size_t key_len)
{
    BwMapEntry *entry = find_entry(m->entries, m->cap, key, key_len, hash_key(key, key_len));
    BwMapValue *old;
    if (entry->key == NULL) {
        return false;
    }
    old = entry->value;
    free(entry->key);
    entry->key = NULL;
    entry->value = NULL;
    entry->tombstone = true;
    --m->len;
    ++m->tombstones;
    /* 整理失败也不影响已完成的删除。 */
    if (m->tombstones >= m->cap / 4 && m->tombstones > m->len) {
        (void)rehash(m, m->cap);
    }
    value_release(old, m->destroy_fn);
    return true;
}

size_t bw_map_len(const BwMap *m)
{
    return m->len;
}

BwMap *bw_map_clone(const BwMap *m, BwValCloneFn clone_fn)
{
    BwMap *copy = bw_map_create(m->cap, m->destroy_fn);
    if (copy == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < m->cap; ++i) {
        const BwMapEntry *entry = &m->entries[i];
        BwMapValue *value;
        if (entry->key == NULL) {
            continue;
        }
        value = entry->value;
        if (value != NULL) {
            if (clone_fn != NULL) {
                void *val = clone_fn(value->val);
                if (val == NULL) {
                    bw_map_destroy(copy);
                    return NULL;
                }
                value = value_create(val);
                if (value == NULL) {
                    if (m->destroy_fn != NULL) {
                        m->destroy_fn(val);
                    }
                    bw_map_destroy(copy);
                    return NULL;
                }
            } else {
                (void)atomic_fetch_add(&value->refs, 1);
            }
        }
        if (!insert_entry(copy, entry->key, entry->key_len, entry->hash, value)) {
            value_release(value, m->destroy_fn);
            bw_map_destroy(copy);
            return NULL;
        }
    }
    return copy;
}

bool bw_map_next(const BwMap *m, BwMapIter *it, const char **key, size_t *key_len, void **val)
{
    while (it->index < m->cap) {
        const BwMapEntry *entry = &m->entries[it->index++];
        if (entry->key != NULL) {
            if (key != NULL) {
                *key = entry->key;
            }
            if (key_len != NULL) {
                *key_len = entry->key_len;
            }
            if (val != NULL) {
                *val = value_get(entry);
            }
            return true;
        }
    }
    return false;
}
