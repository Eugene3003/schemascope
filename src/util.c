#include "util.h"

#include <stdarg.h>

#ifdef _WIN32
#include <windows.h>
#endif

static void out_of_memory(void)
{
    fputs("schemascope: out of memory\n", stderr);
    exit(2);
}

void *xmalloc(size_t size)
{
    void *p = malloc(size ? size : 1);
    if (!p)
        out_of_memory();
    return p;
}

void *xrealloc(void *ptr, size_t size)
{
    void *p = realloc(ptr, size ? size : 1);
    if (!p)
        out_of_memory();
    return p;
}

char *xstrdup(const char *s)
{
    if (!s)
        return NULL;
    size_t size = strlen(s) + 1;
    return memcpy(xmalloc(size), s, size);
}

char *xstrclean(const char *s)
{
    char *copy = xstrdup(s);
    if (!copy)
        return NULL;
    for (unsigned char *p = (unsigned char *)copy; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) {
            *p = '?';
        } else if (p[0] == 0xc2 && p[1] >= 0x80 && p[1] <= 0x9f) {
            p[0] = '?'; /* U+0080 to U+009F are control codes too */
            p[1] = '?';
        }
    }
    return copy;
}

void str_addn(Str *s, const char *text, size_t n)
{
    if (s->len + n + 1 > s->cap) {
        s->cap = (s->len + n + 1) * 2;
        s->data = xrealloc(s->data, s->cap);
    }
    memcpy(s->data + s->len, text, n);
    s->len += n;
    s->data[s->len] = '\0';
}

void str_add(Str *s, const char *text)
{
    str_addn(s, text, strlen(text));
}

void str_addf(Str *s, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vsnprintf(NULL, 0, format, args);
    va_end(args);
    if (n < 0)
        return;

    char *piece = xmalloc((size_t)n + 1);
    va_start(args, format);
    vsnprintf(piece, (size_t)n + 1, format, args);
    va_end(args);
    str_addn(s, piece, (size_t)n);
    free(piece);
}

char *str_take(Str *s)
{
    char *data = s->data ? s->data : xstrdup("");
    *s = (Str){0};
    return data;
}

#ifdef _WIN32
/* The caller frees it. */
static wchar_t *wide_text(const char *text)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (n <= 0)
        return NULL;
    wchar_t *wide = xmalloc((size_t)n * sizeof *wide);
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, n);
    return wide;
}
#endif

FILE *fopen_utf8(const char *path, const char *mode)
{
#ifdef _WIN32
    wchar_t *wide = wide_text(path), *wide_mode = wide_text(mode);
    FILE *f = wide && wide_mode ? _wfopen(wide, wide_mode) : NULL;
    free(wide);
    free(wide_mode);
    return f;
#else
    return fopen(path, mode);
#endif
}

void remove_utf8(const char *path)
{
#ifdef _WIN32
    wchar_t *wide = wide_text(path);
    if (wide)
        _wremove(wide);
    free(wide);
#else
    remove(path);
#endif
}
