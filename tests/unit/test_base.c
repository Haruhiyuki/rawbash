#include "base/bw_arena.h"
#include "base/bw_map.h"
#include "base/bw_strbuf.h"
#include "base/bw_utf8.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 即使 Release 定义 NDEBUG 也执行断言。 */
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "检查失败：%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void test_arena(void)
{
    BwArena a;
    void *first, *empty;
    unsigned char *large;
    char *dup;
    bw_arena_init(&a, 128);
    first = bw_arena_alloc(&a, 8, 16);
    CHECK(first != NULL && (uintptr_t)first % 16 == 0);
    memset(first, 0x42, 8);
    empty = bw_arena_alloc(&a, 0, 32);
    CHECK(empty != NULL && (uintptr_t)empty % 32 == 0);
    CHECK(empty != first);
    large = bw_arena_alloc(&a, 8192, 4096);
    CHECK(large != NULL && (uintptr_t)large % 4096 == 0);
    memset(large, 0x55, 8192);
    for (size_t i = 0; i < 64; ++i) {
        void *p = bw_arena_alloc(&a, 24, 8);
        CHECK(p != NULL && (uintptr_t)p % 8 == 0);
        memset(p, 0x99, 24);
    }
    CHECK(((unsigned char *)first)[0] == 0x42 && large[8191] == 0x55);
    dup = bw_arena_strndup(&a, "a\0b", 3);
    CHECK(dup != NULL && memcmp(dup, "a\0b\0", 4) == 0);
    CHECK(bw_arena_alloc(&a, SIZE_MAX, 2) == NULL);
    CHECK(bw_arena_alloc(&a, 1, 0) == NULL);
    CHECK(bw_arena_strndup(&a, "", SIZE_MAX) == NULL);
    bw_arena_reset(&a);
    CHECK(bw_arena_alloc(&a, 8, 16) == first);
    bw_arena_reset(&a);
    bw_arena_reset(&a);
    bw_arena_destroy(&a);
    bw_arena_destroy(&a);
    bw_arena_init(&a, 0);
    {
        typedef union { long long ll; double d; void *p; } BwMaxAlign;
        CHECK(bw_arena_alloc(&a, 12, _Alignof(BwMaxAlign)) != NULL);
    }
    bw_arena_destroy(&a);
    bw_arena_init(&a, 1);
    CHECK(bw_arena_alloc(&a, 1, 3) != NULL);
    CHECK(bw_arena_strndup(&a, NULL, 0) != NULL);
    bw_arena_destroy(&a);
}

static void test_strbuf(void)
{
    BwStrBuf sb;
    BwSlice slice;
    char *out;
    size_t len;
    bw_sb_init(&sb);
    out = bw_sb_detach(&sb, &len);
    CHECK(out != NULL && len == 0 && out[0] == '\0');
    free(out);
    CHECK(bw_sb_reserve(&sb, 0));
    CHECK(sb.data != NULL && sb.data[0] == '\0');
    CHECK(bw_sb_append(&sb, "a\0b", 3));
    CHECK(bw_sb_push_char(&sb, '\0'));
    CHECK(bw_sb_append_cstr(&sb, "x"));
    CHECK(bw_sb_appendf(&sb, "%s:%d", "值", 42));
    slice.data = sb.data;
    slice.len = sb.len;
    CHECK(slice.len == sizeof("a\0b\0x值:42") - 1);
    CHECK(memcmp(slice.data, "a\0b\0x值:42", slice.len + 1) == 0);
    CHECK(!bw_sb_reserve(&sb, SIZE_MAX));
    CHECK(sb.len == slice.len);
    out = bw_sb_detach(&sb, &len);
    CHECK(out != NULL && len == slice.len && memcmp(out, "a\0b\0x值:42", len + 1) == 0);
    CHECK(sb.data == NULL && sb.len == 0 && sb.cap == 0);
    free(out);

    for (size_t i = 0; i < 100; ++i) {
        CHECK(bw_sb_push_char(&sb, 'a'));
    }
    CHECK(sb.len == 100 && sb.data[100] == '\0');
    CHECK(bw_sb_append(&sb, sb.data, sb.len));
    CHECK(sb.len == 200 && sb.data[199] == 'a' && sb.data[200] == '\0');
    CHECK(bw_sb_appendf(&sb, "%s", sb.data));
    CHECK(sb.len == 400 && sb.data[399] == 'a' && sb.data[400] == '\0');
    bw_sb_clear(&sb);
    CHECK(sb.len == 0 && sb.data[0] == '\0');
    CHECK(bw_sb_append(&sb, NULL, 0) && sb.len == 0);
    bw_sb_destroy(&sb);
    bw_sb_destroy(&sb);
}

static void test_utf8(void)
{
    static const uint32_t scalars[] = {
        0, 0x41, 0x7f, 0x80, 0x7ff, 0x800, 0xd7ff, 0xe000, 0xffff,
        0x10000, 0x1f600, 0x10ffff
    };
    static const char *invalid[] = {
        "\x80", "\xc0\x80", "\xc1\xbf", "\xe0\x80\x80", "\xed\xa0\x80",
        "\xf0\x80\x80\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80",
        "\xff", "\xe4\xb8", "\xe4\x41"
    };
    static const char sample[] = "A\0\xe4\xb8\xad\xf0\x9f\x98\x80";
    static const uint16_t expected[] = {0x41, 0, 0x4e2d, 0xd83d, 0xde00, 0};
    static const uint16_t lone[] = {0xd800, 0x41, 0xdc00, 0xdbff, 0xdfff};
    BwStrBuf out;
    uint16_t *u16;
    size_t len;
    uint32_t cp;
    char bytes[4];
    CHECK(bw_utf8_bom_size(NULL, 0) == 0);
    CHECK(bw_utf8_bom_size("", 0) == 0);
    CHECK(bw_utf8_bom_size("\xef", 1) == 0);
    CHECK(bw_utf8_bom_size("\xef\xbb", 2) == 0);
    CHECK(bw_utf8_bom_size("\xef\xbb\xbe", 3) == 0);
    CHECK(bw_utf8_bom_size("\xef\xbb\xbf", 3) == 3);
    CHECK(bw_utf8_bom_size("\xef\xbb\xbf" "echo", 7) == 3);
    CHECK(bw_utf8_decode(NULL, 0, &cp) == 0);
    for (size_t i = 0; i < sizeof(scalars) / sizeof(scalars[0]); ++i) {
        size_t n = bw_utf8_encode(scalars[i], bytes);
        size_t want = scalars[i] <= 0x7f ? 1 : scalars[i] <= 0x7ff ? 2 :
            scalars[i] <= 0xffff ? 3 : 4;
        CHECK(n == want && bw_utf8_decode(bytes, n, &cp) == n && cp == scalars[i]);
    }
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        CHECK(bw_utf8_decode(invalid[i], strlen(invalid[i]), &cp) == 1 && cp == 0xfffd);
    }
    CHECK(bw_utf8_encode(0xd800, bytes) == 3 && memcmp(bytes, "\xef\xbf\xbd", 3) == 0);
    CHECK(bw_utf8_encode(0x110000, bytes) == 3 && memcmp(bytes, "\xef\xbf\xbd", 3) == 0);
    CHECK(bw_utf8_to_utf16(sample, sizeof(sample) - 1, &u16, &len));
    CHECK(len == 5 && memcmp(u16, expected, sizeof(expected)) == 0);
    bw_sb_init(&out);
    CHECK(bw_utf16_to_utf8(u16, len, &out));
    CHECK(out.len == sizeof(sample) - 1 && memcmp(out.data, sample, sizeof(sample)) == 0);
    free(u16);
    bw_sb_clear(&out);
    CHECK(bw_utf16_to_utf8(lone, sizeof(lone) / sizeof(lone[0]), &out));
    CHECK(out.len == 11 && memcmp(out.data, "\xef\xbf\xbd" "A" "\xef\xbf\xbd\xf4\x8f\xbf\xbf", 12) == 0);
    CHECK(bw_utf8_to_utf16("\xc0\x80", 2, &u16, &len));
    CHECK(len == 2 && u16[0] == 0xfffd && u16[1] == 0xfffd && u16[2] == 0);
    free(u16);
    CHECK(bw_utf8_to_utf16(NULL, 0, &u16, &len) && len == 0 && u16[0] == 0);
    free(u16);
    CHECK(!bw_utf8_to_utf16(NULL, SIZE_MAX, &u16, &len));
    CHECK(!bw_utf16_to_utf8(NULL, SIZE_MAX, &out));
    bw_sb_destroy(&out);

    CHECK(bw_wcwidth(0) == 0 && bw_wcwidth('a') == 1);
    CHECK(bw_wcwidth('\n') == -1 && bw_wcwidth(0x7f) == -1 && bw_wcwidth(0x85) == -1);
    CHECK(bw_wcwidth(0x4e2d) == 2 && bw_wcwidth(0x3042) == 2);
    CHECK(bw_wcwidth(0xac00) == 2 && bw_wcwidth(0xff21) == 2 && bw_wcwidth(0x20000) == 2);
    CHECK(bw_wcwidth(0x0301) == 0 && bw_wcwidth(0x3099) == 0 && bw_wcwidth(0xfe0f) == 0);
    CHECK(bw_wcwidth(0x200d) == 0 && bw_wcwidth(0x1f600) == 2 && bw_wcwidth(0xd800) == -1);
}

static size_t destroyed;
static size_t clone_calls;
static size_t clone_fail_after;

static void destroy_int(void *val)
{
    ++destroyed;
    free(val);
}

static int *make_int(int n)
{
    int *p = malloc(sizeof(*p));
    CHECK(p != NULL);
    *p = n;
    return p;
}

static void *clone_int(const void *val)
{
    if (clone_calls++ == clone_fail_after) {
        return NULL;
    }
    return make_int(*(const int *)val);
}

static void test_map_tombstones(void)
{
    BwMap *m = bw_map_create(0, NULL);
    int values[512];
    char key[32];
    int count;
    CHECK(m != NULL && bw_map_len(m) == 0);
    /* 在初始八个槽中 a、i、q 哈希低三位相同。 */
    CHECK(bw_map_set(m, "a", 1, &values[0]));
    CHECK(bw_map_set(m, "i", 1, &values[1]));
    CHECK(bw_map_set(m, "q", 1, &values[2]));
    CHECK(bw_map_delete(m, "a", 1));
    CHECK(bw_map_has(m, "i", 1) && bw_map_get(m, "q", 1) == &values[2]);
    CHECK(bw_map_set(m, "q", 1, &values[3]) && bw_map_len(m) == 2);
    CHECK(bw_map_get(m, "q", 1) == &values[3]);
    CHECK(bw_map_set(m, "y", 1, NULL) && bw_map_has(m, "y", 1));
    CHECK(bw_map_get(m, "y", 1) == NULL);
    CHECK(!bw_map_has(m, "z", 1) && !bw_map_delete(m, "z", 1));
    CHECK(bw_map_delete(m, "i", 1) && bw_map_delete(m, "q", 1));
    CHECK(bw_map_delete(m, "y", 1) && bw_map_len(m) == 0);
    for (int round = 0; round < 4; ++round) {
        for (size_t i = 0; i < 512; ++i) {
            count = snprintf(key, sizeof(key), "%d:%zu", round, i);
            CHECK(count > 0 && (size_t)count < sizeof(key));
            values[i] = (int)i;
            CHECK(bw_map_set(m, key, (size_t)count, &values[i]));
        }
        CHECK(bw_map_len(m) == 512);
        for (size_t i = 0; i < 512; ++i) {
            count = snprintf(key, sizeof(key), "%d:%zu", round, i);
            CHECK(count > 0 && (size_t)count < sizeof(key));
            CHECK(bw_map_get(m, key, (size_t)count) == &values[i]);
            if (i % 2 == 0) {
                CHECK(bw_map_delete(m, key, (size_t)count));
            }
        }
        CHECK(bw_map_len(m) == 256);
        {
            BwMapIter it = {0};
            const char *found_key;
            size_t found_len, n = 0;
            void *val;
            while (bw_map_next(m, &it, &found_key, &found_len, &val)) {
                CHECK(found_key[found_len] == '\0' && *(int *)val % 2 == 1);
                CHECK(bw_map_get(m, found_key, found_len) == val);
                ++n;
            }
            CHECK(n == 256 && !bw_map_next(m, &it, NULL, NULL, NULL));
        }
        for (size_t i = 1; i < 512; i += 2) {
            count = snprintf(key, sizeof(key), "%d:%zu", round, i);
            CHECK(count > 0 && (size_t)count < sizeof(key));
            CHECK(bw_map_delete(m, key, (size_t)count));
        }
        CHECK(bw_map_len(m) == 0);
    }
    bw_map_destroy(m);
    CHECK(bw_map_create(SIZE_MAX, NULL) == NULL);
}

static void test_map_clone(void)
{
    char key[] = "x\0y";
    BwMap *m = bw_map_create(3, destroy_int);
    BwMap *shallow, *deep;
    int *value = make_int(11);
    destroyed = 0;
    CHECK(m != NULL);
    CHECK(bw_map_set(m, key, 3, value));
    key[0] = 'z';
    CHECK(bw_map_get(m, "x\0y", 3) == value);
    CHECK(!bw_map_has(m, key, 3) && !bw_map_has(m, "x", 1));
    CHECK(bw_map_set(m, "x\0y", 3, value) && destroyed == 0);
    CHECK(bw_map_set(m, NULL, 0, make_int(22)));
    CHECK(bw_map_get(m, "", 0) != NULL);
    CHECK(bw_map_set(m, "null", 4, NULL) && bw_map_has(m, "null", 4));
    CHECK(bw_map_len(m) == 3);
    clone_calls = 0;
    clone_fail_after = 1;
    CHECK(bw_map_clone(m, clone_int) == NULL);
    CHECK(clone_calls == 2 && destroyed == 1 && bw_map_get(m, "x\0y", 3) == value);

    clone_calls = 0;
    clone_fail_after = SIZE_MAX;
    deep = bw_map_clone(m, clone_int);
    shallow = bw_map_clone(m, NULL);
    CHECK(deep != NULL && shallow != NULL && clone_calls == 2);
    CHECK(bw_map_len(deep) == 3 && bw_map_len(shallow) == 3);
    CHECK(bw_map_has(deep, "null", 4) && bw_map_get(deep, "null", 4) == NULL);
    CHECK(bw_map_get(shallow, "x\0y", 3) == value);
    CHECK(bw_map_get(deep, "x\0y", 3) != value);
    CHECK(*(int *)bw_map_get(deep, "x\0y", 3) == 11);

    /* 替换及删除不破坏浅克隆中仍引用的原值。 */
    CHECK(bw_map_set(m, "x\0y", 3, make_int(33)) && destroyed == 1);
    CHECK(*(int *)bw_map_get(shallow, "x\0y", 3) == 11);
    CHECK(bw_map_delete(m, "", 0) && destroyed == 1);
    CHECK(*(int *)bw_map_get(shallow, "", 0) == 22);
    bw_map_destroy(m);
    CHECK(destroyed == 2 && *(int *)bw_map_get(shallow, "x\0y", 3) == 11);
    CHECK(bw_map_delete(shallow, "x\0y", 3) && destroyed == 3);
    bw_map_destroy(shallow);
    CHECK(destroyed == 4);
    CHECK(*(int *)bw_map_get(deep, "x\0y", 3) == 11);
    bw_map_destroy(deep);
    CHECK(destroyed == 6);

    /* 独占值替换、删除时应立即释放。 */
    m = bw_map_create(8, destroy_int);
    CHECK(m != NULL);
    CHECK(bw_map_set(m, "key", 3, make_int(7)));
    CHECK(bw_map_set(m, "key", 3, make_int(8)) && destroyed == 7);
    CHECK(bw_map_delete(m, "key", 3) && destroyed == 8);
    bw_map_destroy(m);
    bw_map_destroy(NULL);
}

int main(void)
{
    test_arena();
    test_strbuf();
    test_map_tombstones();
    test_map_clone();
    test_utf8();
    puts("基础库测试全部通过");
    return EXIT_SUCCESS;
}
