#include "tools.h"
#include <time.h>
#include <ctype.h>

static int invalid(Tool *t, const char *arg)
{
    diagnostic(t, arg, "invalid option", 0);
    return 1;
}

int tool_ln(Tool *t, int argc, char **argv)
{
    bool symbolic = false, force = false, options = true;
    int n = 0;
    for (int i = 0; i < argc; ++i) {
        const char *a = argv[i];
        if (options && !strcmp(a, "--help")) return tool_help(t,
            "Usage: ln [-s] [-f] TARGET... LINK_NAME|DIRECTORY\n  --help  display this help and exit\n");
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (++a; *a; ++a) {
                if (*a == 's') symbolic = true;
                else if (*a == 'f') force = true;
                else return invalid(t, argv[i]);
            }
        } else argv[n++] = argv[i];
    }
    if (n < 2) { diagnostic(t, NULL, "missing operand", 0); return 1; }
    BwStat st = {0};
    bool dir = bw_pal_stat(t->cwd, argv[n-1], true, &st) && st.is_dir;
    if (!dir && n > 2) { diagnostic(t, argv[n-1], "not a directory", 0); return 1; }
    for (int i = 0; i < n-1; ++i) {
        BwStrBuf path = {0};
        const char *target = argv[i], *dest = argv[n-1], *base = target;
        if (dir) {
            for (const char *p = target; *p; ++p) {
#ifdef _WIN32
                if (separator(*p)) base = p+1;
#else
                if (*p == '/') base = p+1;
#endif
            }
            if (!*base || !join_path(&path, dest, base)) {
                diagnostic(t, target, "invalid link operand", 0);
                bw_sb_destroy(&path);
                continue;
            }
            dest = path.data;
        }
        int e = 0;
        BwStat source = {0}, existing = {0};
        bool destination_exists = bw_pal_stat(t->cwd, dest, false, &existing);
        if (!symbolic && (!bw_pal_stat(t->cwd, target, false, &source) || source.is_dir)) {
            diagnostic(t, target, "invalid hard link target", 0);
            bw_sb_destroy(&path);
            continue;
        }
        if (destination_exists && existing.is_dir) {
            diagnostic(t, dest, "cannot replace directory", 0);
            bw_sb_destroy(&path);
            continue;
        }
        bool same = false;
        if (force && destination_exists) {
            BwStrBuf resolved = {0}, parent = {0}, target_path = {0};
            const char *cwd = t->cwd;
            bool resolved_dest = bw_pal_resolve_path(t->cwd, dest, &resolved);
            if (symbolic && resolved_dest) {
                const char *slash = strrchr(resolved.data, '/');
#ifdef _WIN32
                const char *backslash = strrchr(resolved.data, '\\');
                if (backslash && (!slash || backslash > slash)) slash = backslash;
#endif
                if (slash && bw_sb_append(&parent, resolved.data, (size_t)(slash-resolved.data+1)))
                    cwd = parent.data;
            }
            same = resolved_dest && bw_pal_resolve_path(cwd, target, &target_path) &&
                !strcmp(resolved.data,target_path.data);
            BwStat src = {0};
            if (!same && existing.is_regular && bw_pal_stat(cwd, target, true, &src) && src.is_regular) {
                BwFd *a = bw_fd_open_raw(cwd, target, BW_OPEN_READ, NULL);
                BwFd *b = bw_fd_open_raw(t->cwd, dest, BW_OPEN_READ, NULL);
                same = a && b && bw_fd_same_file(a,b);
                bw_fd_release(a); bw_fd_release(b);
            }
            bw_sb_destroy(&resolved); bw_sb_destroy(&parent); bw_sb_destroy(&target_path);
        }
        if (same) diagnostic(t, dest, "target and link are the same file", 0);
        else if (!bw_pal_link(t->cwd, target, dest, symbolic, force, &e))
            diagnostic(t, dest, "cannot create link", e);
        bw_sb_destroy(&path);
    }
    return t->failed;
}

static const char *file_type(const BwStat *s)
{
    return s->is_symlink ? "symbolic link" : s->is_dir ? "directory" :
           s->is_regular ? "regular file" : "other";
}

int tool_stat(Tool *t, int argc, char **argv)
{
    const char *format = "  File: %n\n  Size: %s\t%F\nAccess: (%A)\nModify: %Y";
    bool follow = false, options = true;
    int n = 0;
    for (int i = 0; i < argc; ++i) {
        const char *a = argv[i];
        if (options && !strcmp(a, "--help")) return tool_help(t,
            "Usage: stat [-L] [-c FORMAT | --format=FORMAT] FILE...\n  --help  display this help and exit\n");
        if (options && !strcmp(a, "--")) options = false;
        else if (options && !strcmp(a, "-L")) follow = true;
        else if (options && !strncmp(a, "--format=", 9)) format = a+9;
        else if (options && !strncmp(a, "-c", 2)) {
            format = a[2] ? a+2 : (++i < argc ? argv[i] : NULL);
            if (!format) return invalid(t, a);
        } else if (options && a[0] == '-' && a[1]) return invalid(t, a);
        else argv[n++] = argv[i];
    }
    if (!n) { diagnostic(t, NULL, "missing operand", 0); return 1; }
    for (int i = 0; i < n; ++i) {
        BwStat st = {0};
        if (!bw_pal_stat(t->cwd, argv[i], follow, &st)) {
            diagnostic(t, argv[i], "cannot stat", ENOENT); continue;
        }
        char perm[11] = {st.is_symlink ? 'l' : st.is_dir ? 'd' : '-'};
        unsigned mode = 0;
        for (size_t j = 0; j < 3; ++j) {
            perm[1+j*3] = st.readable ? 'r' : '-';
            perm[2+j*3] = st.writable ? 'w' : '-';
            perm[3+j*3] = st.executable ? 'x' : '-';
            mode = (mode << 3) | (st.readable ? 4u : 0u) | (st.writable ? 2u : 0u) | (st.executable ? 1u : 0u);
        }
        mode |= st.is_symlink ? 0120000u : st.is_dir ? 0040000u : st.is_regular ? 0100000u : 0u;
        BwStrBuf line = {0};
        bool ok = true;
        for (const char *p = format; *p && ok; ++p) {
            if (*p != '%' || !p[1]) { ok = bw_sb_push_char(&line, *p); continue; }
            switch (*++p) {
                case 'n': ok = bw_sb_append_cstr(&line, argv[i]); break;
                case 's': ok = bw_sb_appendf(&line, "%" PRIu64, st.size); break;
                case 'Y': ok = bw_sb_appendf(&line, "%" PRId64, st.mtime_sec); break;
                case 'F': ok = bw_sb_append_cstr(&line, file_type(&st)); break;
                case 'A': ok = bw_sb_append_cstr(&line, perm); break;
                case 'f': ok = bw_sb_appendf(&line, "%x", mode); break;
                case 't': ok = bw_sb_push_char(&line, '0'); break;
                case '%': ok = bw_sb_push_char(&line, '%'); break;
                default: ok = bw_sb_push_char(&line, '?'); break;
            }
        }
        if (ok && bw_sb_push_char(&line, '\n')) emit(t, line.data, line.len);
        else diagnostic(t, NULL, "memory exhausted", ENOMEM);
        bw_sb_destroy(&line);
    }
    return t->failed;
}

static int days_in_year(int year)
{
    return year%4==0 && (year%100!=0 || year%400==0) ? 366 : 365;
}

static void iso_week(const struct tm *tm, int *year, int *week)
{
    *year = tm->tm_year+1900;
    int thursday = tm->tm_yday+3-(tm->tm_wday+6)%7;
    if (thursday<0) { --*year; thursday+=days_in_year(*year); }
    else if (thursday>=days_in_year(*year)) { thursday-=days_in_year(*year); ++*year; }
    *week = thursday/7+1;
}

static bool date_format(BwStrBuf *b, const char *format, const struct tm *tm, time_t now, long ns, bool utc)
{
    for (const char *p = format; *p; ++p) {
        if (*p != '%') { if (!bw_sb_push_char(b, *p)) return false; continue; }
        if (!*++p) return bw_sb_push_char(b, '%');
        const char *sub = NULL;
        bool ok = true, colon = *p==':' && p[1]=='z';
        if (colon) ++p;
        switch (*p) {
            case 's': ok = bw_sb_appendf(b, "%" PRIdMAX, (intmax_t)now); break;
            case 'N': ok = bw_sb_appendf(b, "%09ld", ns); break;
            case 'n': ok = bw_sb_push_char(b, '\n'); break;
            case 't': ok = bw_sb_push_char(b, '\t'); break;
            case 'h': sub = "%b"; break;
            case 'F': sub = "%Y-%m-%d"; break;
            case 'T': sub = "%H:%M:%S"; break;
            case 'R': sub = "%H:%M"; break;
            case 'D': sub = "%m/%d/%y"; break;
            case 'r': sub = "%I:%M:%S %p"; break;
            case 'e': ok = bw_sb_appendf(b, "%2d", tm->tm_mday); break;
            case 'k': ok = bw_sb_appendf(b, "%2d", tm->tm_hour); break;
            case 'l': ok = bw_sb_appendf(b, "%2d", tm->tm_hour % 12 ? tm->tm_hour % 12 : 12); break;
            case 'u': ok = bw_sb_appendf(b, "%d", tm->tm_wday ? tm->tm_wday : 7); break;
            case 'V': case 'g': case 'G': {
                int year=0,week=0;
                iso_week(tm,&year,&week);
                ok = bw_sb_appendf(b,*p=='G' ? "%04d" : "%02d",*p=='V' ? week : *p=='g' ? year%100 : year);
                break;
            }
            case 'C': ok = bw_sb_appendf(b, "%02d", (tm->tm_year+1900)/100); break;
            case 'z': {
                int minutes = 0;
                if (!utc) {
                    struct tm *g = gmtime(&now);
                    if (!g) return false;
                    struct tm copy = *g;
                    copy.tm_isdst = tm->tm_isdst;
                    minutes = (int)(difftime(now, mktime(&copy))/60);
                }
                int m = abs(minutes);
                ok = bw_sb_appendf(b, colon ? "%c%02d:%02d" : "%c%02d%02d", minutes < 0 ? '-' : '+', m/60, m%60);
                break;
            }
            case 'Z':
                if (utc) { ok = bw_sb_append_cstr(b, "UTC"); break; }
                /* fall through */
            default: {
                /* UCRT 仅接受共同支持的转换符，未知转换保留原文。 */
                if (strchr("aAbBcdHIjmMpSUwWxXyYZ%", *p)) {
                    char fmt[] = {'%', *p, 0}, buf[256] = {0};
                    size_t n = strftime(buf, sizeof(buf), fmt, tm);
                    ok = n == 0 ? *p == 'Z' || *p == 'p' : bw_sb_append(b, buf, n);
                } else ok = bw_sb_push_char(b, '%') && bw_sb_push_char(b, *p);
                break;
            }
        }
        if (!ok || (sub && !date_format(b, sub, tm, now, ns, utc))) return false;
    }
    return true;
}

int tool_date(Tool *t, int argc, char **argv)
{
    bool utc = false;
    const char *format = NULL;
    for (int i = 0; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "--help")) return tool_help(t,
            "Usage: date [-u] [-I[date|seconds]] [+FORMAT]\n  --help  display this help and exit\n");
        if (!strcmp(a, "-u") || !strcmp(a, "--utc")) utc = true;
        else if (!strcmp(a, "-I") || !strcmp(a, "-Idate") || !strcmp(a, "--iso-8601") || !strcmp(a, "--iso-8601=date")) format = "%F";
        else if (!strcmp(a, "-Iseconds") || !strcmp(a, "--iso-8601=seconds")) format = "%FT%T%:z";
        else if (*a == '+') format = a+1;
        else return invalid(t, a);
    }
    struct timespec ts = {0};
    if (!timespec_get(&ts, TIME_UTC)) { ts.tv_sec = time(NULL); ts.tv_nsec = 0; }
    time_t now = ts.tv_sec;
    struct tm *v = utc ? gmtime(&now) : localtime(&now);
    BwStrBuf b = {0};
    if (v) {
        const struct tm copy = *v;
        if (date_format(&b, format ? format : "%a %b %e %T %Z %Y", &copy, now, ts.tv_nsec, utc) &&
            bw_sb_push_char(&b, '\n')) emit(t, b.data, b.len);
        else diagnostic(t, NULL, "cannot format time", 0);
    } else diagnostic(t, NULL, "cannot get time", 0);
    bw_sb_destroy(&b);
    return t->failed;
}
