/* Writing JSON, for the --json output of the commands. */
#ifndef SCHEMASCOPE_JSON_H
#define SCHEMASCOPE_JSON_H

#include "util.h"

/* Start with {0}. `key` names a member of an object and is NULL in an array
 * and for the outermost value. */
typedef struct {
    Str text;
    int depth;
} Json;

void json_open(Json *j, const char *key, char bracket); /* '{' or '[' */
void json_close(Json *j, char bracket);                 /* '}' or ']' */
void json_string(Json *j, const char *key, const char *value); /* NULL: null */
void json_number(Json *j, const char *key, long long value);
void json_bool(Json *j, const char *key, int value);
void json_empty(Json *j, const char *key); /* an array with nothing in it */

/* Write what was built to standard output and start over. */
void json_print(Json *j);

#endif
