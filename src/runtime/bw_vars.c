#include "runtime/bw_internal.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>

char *bw_dup(const char *s, size_t n)
{
    char *p = malloc(n + 1);
    if (p) { memcpy(p, s, n); p[n] = 0; }
    return p;
}
static bool replace(char **slot, const char *s)
{
    char *p = bw_dup(s, strlen(s));
    if (!p) return false;
    free(*slot); *slot = p; return true;
}
BwVar *bw_find_var(const BwShell *sh, const char *name)
{
    for (BwVar *v = sh->vars; v; v = v->next)
        if (!strcmp(v->name, name)) return v;
    return NULL;
}
BwVar *bw_find_global_var(const BwShell *sh, const char *name)
{
    for (BwVar *v = sh->vars; v; v = v->next)
        if (!v->scope && !strcmp(v->name, name)) return v;
    return NULL;
}
static BwVar *new_var(BwShell *sh, const char *name, size_t scope)
{
    BwVar *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->name = bw_dup(name, strlen(name));
    if (!v->name) { free(v); return NULL; }
    v->scope = scope;
    v->next = sh->vars; sh->vars = v; return v;
}
static BwVar *ensure(BwShell *sh, const char *name)
{
    BwVar *v = bw_find_var(sh, name);
    return v ? v : new_var(sh, name, 0);
}
static void free_items(BwArrayItem *it)
{
    while (it) { BwArrayItem *next = it->next; free(it->key); free(it->value); free(it); it = next; }
}
static void free_var(BwVar *v)
{
    free(v->name); free(v->value); free_items(v->items); free(v);
}
void bw_vars_free(BwVar *v)
{
    while (v) { BwVar *next = v->next; free_var(v); v = next; }
}
bool bw_var_shadow(BwShell *sh, const char *name)
{
    BwVar *v = bw_find_var(sh, name);
    if (v && v->scope == sh->scope) return true;
    if (v && (v->attrs & BW_VAR_READONLY)) return false;
    return new_var(sh, name, sh->scope) != NULL;
}
/* 命令级临时赋值保留原变量属性和值，追加赋值可见原值。 */
bool bw_var_temp(BwShell *sh, const char *name)
{
    BwVar *outer = bw_find_var(sh, name);
    if (outer && outer->scope == sh->scope) return true;
    if (!bw_var_shadow(sh, name)) return false;
    if (!outer) return true;
    BwVar *v = bw_find_var(sh, name);
    v->attrs = outer->attrs;
    v->opt_char = outer->opt_char;
    if (outer->value && !replace(&v->value, outer->value)) return false;
    BwArrayItem **slot = &v->items;
    for (BwArrayItem *it = outer->items; it; it = it->next) {
        *slot = calloc(1, sizeof(**slot));
        if (!*slot || !replace(&(*slot)->key, it->key) || !replace(&(*slot)->value, it->value)) return false;
        slot = &(*slot)->next;
    }
    return true;
}
bool bw_var_declare_local(BwShell *sh, const char *name)
{
    return sh->in_func_depth && bw_var_shadow(sh, name);
}
void bw_vars_pop(BwShell *sh)
{
    BwVar **slot = &sh->vars;
    while (*slot) {
        BwVar *v = *slot;
        if (v->scope == sh->scope) { *slot = v->next; free_var(v); }
        else slot = &v->next;
    }
    if (sh->scope) --sh->scope;
}
const char *bw_var_value(const BwVar *v)
{
    if (!v) return NULL;
    if (v->attrs & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY)) {
        for (BwArrayItem *it = v->items; it; it = it->next)
            if (!strcmp(it->key, "0")) return it->value;
        return NULL;
    }
    return v->value;
}
unsigned bw_var_attrs(const BwVar *v) { return v ? v->attrs : 0; }
const char *bw_var_get(const BwShell *sh, const char *name) { return bw_var_value(bw_find_var(sh, name)); }
unsigned bw_var_get_attr(const BwShell *sh, const char *name) { return bw_var_attrs(bw_find_var(sh, name)); }
static bool set_attr(BwVar *v, unsigned attr, bool enabled)
{
    if (!v || (!enabled && (attr & BW_VAR_READONLY) && (v->attrs & BW_VAR_READONLY))) return false;
    if (enabled) {
        unsigned array = attr & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY);
        if (array && !(v->attrs & array)) {
            if (v->attrs & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY)) return false;
            if (v->value) {
                BwArrayItem *it = calloc(1, sizeof(*it));
                if (!it) return false;
                it->key = bw_dup("0", 1);
                if (!it->key) { free(it); return false; }
                it->value = v->value; v->value = NULL; v->items = it;
            }
        }
        v->attrs |= attr;
    } else {
        if (attr & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY)) return false;
        v->attrs &= ~attr;
    }
    return true;
}
bool bw_var_set_attr(BwShell *sh, const char *name, unsigned attr, bool enabled)
{
    return set_attr(ensure(sh, name), attr, enabled);
}
bool bw_var_unset(BwShell *sh, const char *name)
{
    BwVar **p = &sh->vars;
    while (*p) {
        if (!strcmp((*p)->name, name)) {
            BwVar *v = *p;
            if (v->attrs & BW_VAR_READONLY) return false;
            if (!strcmp(name, "OPTIND")) v->opt_char = 0;
            if (sh->in_func_depth && v->scope == sh->scope) {
                free(v->value); v->value = NULL; free_items(v->items); v->items = NULL; v->attrs = 0;
            } else { *p = v->next; free_var(v); }
            return true;
        }
        p = &(*p)->next;
    }
    return true;
}
static bool normalize_key(BwShell *sh, BwVar *v, const char *key, char buf[32], const char **out)
{
    if (v->attrs & BW_VAR_ASSOC_ARRAY) { *out = key; return *key != 0; }
    int64_t idx = 0;
    if (!bw_arithmetic(sh, (BwSlice){key, strlen(key)}, &idx)) return false;
    if (idx < 0) {
        int64_t max = -1;
        for (BwArrayItem *i = v->items; i; i = i->next) {
            int64_t n = strtoll(i->key, NULL, 10);
            if (n > max) max = n;
        }
        if (max == INT64_MAX) return false;
        idx += max + 1;
    }
    if (idx < 0) return false;
    snprintf(buf, 32, "%" PRId64, idx);
    *out = buf; return true;
}
bool bw_var_array_unset(BwShell *sh, const char *name, const char *key)
{
    BwVar *v = bw_find_var(sh, name);
    if (!v) return true;
    if (v->attrs & BW_VAR_READONLY) return false;
    char buf[32]; const char *k;
    if (!normalize_key(sh, v, key, buf, &k)) return false;
    if (!(v->attrs & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY)))
        return strcmp(k, "0") != 0 || bw_var_unset(sh, name);
    BwArrayItem **slot = &v->items;
    while (*slot) {
        if (!strcmp((*slot)->key, k)) {
            BwArrayItem *it = *slot; *slot = it->next;
            it->next = NULL; free_items(it); break;
        }
        slot = &(*slot)->next;
    }
    return true;
}
static bool set_value(BwShell *sh, BwVar *v, char **slot, const char *value)
{
    if (v->attrs & BW_VAR_READONLY) return false;
    if (!strcmp(v->name, "OPTIND")) v->opt_char = 0;
    char buf[32];
    if (v->attrs & BW_VAR_INTEGER) {
        int64_t n = 0;
        if (*value && !bw_arithmetic(sh, (BwSlice){value, strlen(value)}, &n)) return false;
        snprintf(buf, sizeof(buf), "%" PRId64, n);
        value = buf;
    }
    if (!replace(slot, value)) return false;
    /* 同一语法单元内的 HISTSIZE=0; history 也必须立即清空。 */
    if (sh->history && slot == &v->value && !strcmp(v->name, "HISTSIZE") &&
        bw_find_var(sh, v->name) == v)
        bw_history_set_limit(sh->history, bw_history_parse_limit(v->value, 1000));
    return true;
}
bool bw_var_set(BwShell *sh, const char *name, const char *value)
{
    BwVar *v = ensure(sh, name);
    if (!v) return false;
    if (v->attrs & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY))
        return bw_var_array_set(sh, name, "0", value);
    return set_value(sh, v, &v->value, value);
}
bool bw_var_declare_global(BwShell *sh, const char *name, const char *value, unsigned add, unsigned remove)
{
    BwVar *v = bw_find_global_var(sh, name);
    if (!v) {
        /* 新全局变量放在各局部变量之后，不改变可见的遮蔽关系。 */
        v = new_var(sh, name, 0);
        if (!v) return false;
        sh->vars = v->next;
        BwVar **tail = &sh->vars;
        while (*tail) tail = &(*tail)->next;
        *tail = v; v->next = NULL;
    }
    if (remove && !set_attr(v, remove, false)) return false;
    if (!set_attr(v, add & ~(unsigned)BW_VAR_READONLY, true)) return false;
    if (value) {
        if (v->attrs & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY)) {
            if (v->attrs & BW_VAR_READONLY) return false;
            BwArrayItem **slot = &v->items;
            while (*slot && strcmp((*slot)->key, "0")) slot = &(*slot)->next;
            if (!*slot) {
                BwArrayItem *it = calloc(1, sizeof(*it));
                if (!it) return false;
                it->key = bw_dup("0", 1);
                if (!it->key || !set_value(sh, v, &it->value, value)) {
                    free_items(it); return false;
                }
                it->next = v->items; v->items = it;
            } else if (!set_value(sh, v, &(*slot)->value, value)) return false;
        } else if (!set_value(sh, v, &v->value, value)) return false;
    }
    return set_attr(v, add & BW_VAR_READONLY, true);
}
bool bw_array_clear_var(BwVar *v, unsigned attr)
{
    if (!v || (v->attrs & BW_VAR_READONLY)) return false;
    if (!set_attr(v, attr, true)) return false;
    free(v->value); v->value = NULL;
    free_items(v->items); v->items = NULL;
    return true;
}
bool bw_var_array_clear(BwShell *sh, const char *name, unsigned attr)
{
    return bw_array_clear_var(ensure(sh, name), attr);
}
bool bw_array_set_var(BwShell *sh, BwVar *v, const char *key, const char *value)
{
    if (!v || (v->attrs & BW_VAR_READONLY)) return false;
    if (!(v->attrs & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY)) &&
        !set_attr(v, BW_VAR_INDEXED_ARRAY, true)) return false;
    char buf[32]; const char *k;
    if (!normalize_key(sh, v, key, buf, &k)) return false;
    BwArrayItem **slot = &v->items;
    while (*slot) {
        if (!strcmp((*slot)->key, k)) return set_value(sh, v, &(*slot)->value, value);
        if (!(v->attrs & BW_VAR_ASSOC_ARRAY) && strtoll((*slot)->key, NULL, 10) > strtoll(k, NULL, 10)) break;
        slot = &(*slot)->next;
    }
    BwArrayItem *it = calloc(1, sizeof(*it));
    if (!it) return false;
    it->key = bw_dup(k, strlen(k));
    if (!it->key || !set_value(sh, v, &it->value, value)) {
        free(it->key); free(it->value); free(it); return false;
    }
    it->next = *slot; *slot = it; return true;
}
/* 顺序写入使用单调游标，保留稀疏数组中的未覆盖元素。 */
bool bw_array_set_index_next(BwShell *sh, BwVar *v, BwArrayItem ***cursor,
                             int64_t index, const char *value)
{
    if (!v || !(v->attrs & BW_VAR_INDEXED_ARRAY) || (v->attrs & BW_VAR_READONLY)) return false;
    char key[32];
    snprintf(key, sizeof(key), "%" PRId64, index);
    /* 先处理整数表达式的副作用，再定位插入点。算术赋值只能插入或更新项，
       不会删除已写入的节点，因此顺序游标仍然有效。 */
    char integer[32];
    if (v->attrs & BW_VAR_INTEGER) {
        int64_t n = 0;
        if (*value && !bw_arithmetic(sh, (BwSlice){value, strlen(value)}, &n)) return false;
        snprintf(integer, sizeof(integer), "%" PRId64, n);
        value = integer;
    }
    if (!strcmp(v->name, "OPTIND")) v->opt_char = 0;
    BwArrayItem **slot = *cursor ? *cursor : &v->items;
    while (*slot && strtoll((*slot)->key, NULL, 10) < index) slot = &(*slot)->next;
    if (*slot && !strcmp((*slot)->key, key)) {
        if (!replace(&(*slot)->value, value)) return false;
    } else {
        BwArrayItem *it = calloc(1, sizeof(*it));
        if (!it) return false;
        it->key = bw_dup(key, strlen(key));
        if (!it->key || !replace(&it->value, value)) {
            free_items(it); return false;
        }
        it->next = *slot; *slot = it;
    }
    *cursor = &(*slot)->next;
    return true;
}
bool bw_var_array_set(BwShell *sh, const char *name, const char *key, const char *value)
{
    return bw_array_set_var(sh, ensure(sh, name), key, value);
}
const char *bw_var_array_get(const BwShell *sh, const char *name, const char *key)
{
    BwVar *v = bw_find_var(sh, name);
    if (!v) return NULL;
    if (!(v->attrs & (BW_VAR_INDEXED_ARRAY | BW_VAR_ASSOC_ARRAY)))
        return !strcmp(key, "0") ? v->value : NULL;
    /* 公共读取接口只接受已求值的下标，展开层负责算术求值。 */
    if (!(v->attrs & BW_VAR_ASSOC_ARRAY) && key[0] == '-') {
        char buf[32]; const char *k;
        if (!normalize_key((BwShell *)sh, v, key, buf, &k)) return NULL;
        for (BwArrayItem *it = v->items; it; it = it->next)
            if (!strcmp(it->key, k)) return it->value;
        return NULL;
    }
    for (BwArrayItem *it = v->items; it; it = it->next)
        if (!strcmp(it->key, key)) return it->value;
    return NULL;
}
bool bw_array_append_var(BwShell *sh, BwVar *v, const char *value)
{
    int64_t max = v && v->value ? 0 : -1;
    if (v && (v->attrs & BW_VAR_ASSOC_ARRAY)) return false;
    for (BwArrayItem *it = v ? v->items : NULL; it; it = it->next) {
        int64_t n = strtoll(it->key, NULL, 10);
        if (n > max) max = n;
    }
    if (max == INT64_MAX) return false;
    char buf[32]; snprintf(buf, sizeof(buf), "%" PRId64, max + 1);
    return bw_array_set_var(sh, v, buf, value);
}
bool bw_var_array_append(BwShell *sh, const char *name, const char *value)
{
    return bw_array_append_var(sh, ensure(sh, name), value);
}
size_t bw_var_array_len(const BwShell *sh, const char *name)
{
    BwVar *v = bw_find_var(sh, name);
    size_t count = v && v->value ? 1 : 0;
    for (BwArrayItem *it = v ? v->items : NULL; it; it = it->next) ++count;
    return count;
}
static bool array_list(const BwShell *sh, const char *name, BwStrList *out, bool keys)
{
    BwVar *v = bw_find_var(sh, name);
    if (!v) return true;
    if (v->value) {
        const char *s = keys ? "0" : v->value;
        return bw_strlist_push(out, s, strlen(s));
    }
    for (BwArrayItem *it = v->items; it; it = it->next) {
        const char *s = keys ? it->key : it->value;
        if (!bw_strlist_push(out, s, strlen(s))) return false;
    }
    return true;
}
bool bw_var_array_all(const BwShell *sh, const char *name, BwStrList *out) { return array_list(sh, name, out, false); }
bool bw_var_array_keys(const BwShell *sh, const char *name, BwStrList *out) { return array_list(sh, name, out, true); }
bool bw_vars_clone(BwShell *dst, const BwShell *src)
{
    BwVar **slot = &dst->vars;
    for (BwVar *v = src->vars; v; v = v->next) {
        BwVar *n = calloc(1, sizeof(*n));
        if (!n) return false;
        *slot = n; slot = &n->next;
        n->scope = v->scope; n->attrs = v->attrs; n->opt_char = v->opt_char;
        n->name = bw_dup(v->name, strlen(v->name));
        if (!n->name || (v->value && !replace(&n->value, v->value))) return false;
        BwArrayItem **item = &n->items;
        for (BwArrayItem *it = v->items; it; it = it->next) {
            *item = calloc(1, sizeof(**item));
            if (!*item) return false;
            if (!replace(&(*item)->key, it->key) || !replace(&(*item)->value, it->value)) return false;
            item = &(*item)->next;
        }
    }
    return true;
}
void bw_var_iter(const BwShell *sh, BwVarIterFn fn, void *ud)
{
    for (BwVar *v = sh->vars; v; v = v->next)
        if (bw_find_var(sh, v->name) == v && !fn(v->name, v, ud)) break;
}
bool bw_var_iter_exports(const BwShell *sh, const BwEnvKV *extra, size_t n, BwEnvKV **out, size_t *count)
{
    size_t cap = n;
    for (BwVar *v = sh->vars; v; v = v->next) ++cap;
    BwEnvKV *env = calloc(cap ? cap : 1, sizeof(*env));
    if (!env) return false;
    size_t len = 0;
    /* PAL 按最后一项折叠 Windows 环境名，命令级赋值必须优先。 */
    for (size_t scope = 0; scope <= sh->scope; ++scope) {
        size_t begin = len;
        for (BwVar *v = sh->vars; v; v = v->next) {
            if (v->scope != scope || bw_find_var(sh, v->name) != v || !(v->attrs & BW_VAR_EXPORT) || !v->value) continue;
            env[len++] = (BwEnvKV){v->name, strlen(v->name), v->value, strlen(v->value)};
        }
        for (size_t lo = begin, hi = len; lo < hi && lo < --hi; ++lo) {
            BwEnvKV tmp = env[lo]; env[lo] = env[hi]; env[hi] = tmp;
        }
    }
    for (size_t j = 0; j < n; ++j) {
        size_t i = 0;
        while (i < len && (env[i].name_len != extra[j].name_len ||
               memcmp(env[i].name, extra[j].name, env[i].name_len))) ++i;
        if (i < len) { memmove(env + i, env + i + 1, (len - i - 1) * sizeof(*env)); --len; }
        env[len++] = extra[j];
    }
    *out = env; *count = len; return true;
}
