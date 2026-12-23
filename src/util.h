#ifndef SCHEMASCOPE_UTIL_H
#define SCHEMASCOPE_UTIL_H

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* These never return NULL: they exit if memory runs out. */
void *xmalloc(size_t size);
void *xrealloc(void *ptr, size_t size);
char *xstrdup(const char *s); /* NULL stays NULL */

/* A copy that is safe to print. A database is untrusted input and a name in it
 * could carry terminal escape codes, so control characters become '?'. */
char *xstrclean(const char *s); /* NULL stays NULL */

/* Append one zeroed item to a growable array and give back its address. */
#define PUSH(items, count)                                                  \
    ((items) = xrealloc((items), (size_t)((count) + 1) * sizeof *(items)), \
     memset(&(items)[(count)], 0, sizeof *(items)),                         \
     &(items)[(count)++])

/* A growable string. Start with {0}. */
typedef struct {
    char *data;
    size_t len, cap;
} Str;

void str_addn(Str *s, const char *text, size_t n);
void str_add(Str *s, const char *text);
void str_addf(Str *s, const char *format, ...);
char *str_take(Str *s); /* the text, never NULL; the caller frees it */

/* Add text as a JSON string, quotes included. Bytes that are not UTF-8 become
 * U+FFFD, so that the result is always valid JSON. */
void str_add_json(Str *s, const char *text);

/* fopen() and remove() that take a UTF-8 path on every system. */
FILE *fopen_utf8(const char *path, const char *mode);
void remove_utf8(const char *path);
/* A file that must not be there yet, open for writing. NULL after saying why. */
FILE *fopen_new(const char *path);

#endif
