/* Just enough reading of SQL text to compare two definitions. */
#ifndef SCHEMASCOPE_SQL_H
#define SCHEMASCOPE_SQL_H

#include "util.h"

/* Add a name to SQL, in double quotes. */
void sql_add_name(Str *out, const char *name);

/* The length of the first statement of a script, its semicolon included, or of
 * the whole text when none ends. Writes to the text and puts it back. */
size_t sql_statement_length(char *script);

/* In a normalized text the tokens are separated by this. */
#define SQL_SEPARATOR '\x1f'

/* Control characters other than tabs and line ends. */
int sql_has_control(const char *sql);

/* Does every parenthesis close, and none before it opens? */
int sql_parentheses_match(const char *sql);

/* Skip white space and comments. */
const char *sql_skip_blank(const char *p);

/* SQL reduced to its tokens, so that layout, comments, letter case and quoted
 * names do not count as differences. The caller frees it. */
char *sql_normalize(const char *sql);

/* Do the two say the same, comparing them normalized? */
int sql_same(const char *a, const char *b);

/* Does the text use this name anywhere? */
int sql_mentions(const char *sql, const char *name);

/* From the first parenthesis on: the part of CREATE TABLE after the name. */
const char *sql_body(const char *create_table);

/* One entry between the parentheses of CREATE TABLE. */
typedef struct {
    char *name; /* the column, or NULL for a table constraint */
    char *text; /* the definition as written, on one line, safe to print */
    char *key;  /* the definition normalized, to compare with */
    char *sql;  /* the whole entry on one line, exact, to run again */
} Item;

/* Split CREATE TABLE into its entries. Returns how many. */
int sql_items(const char *create_table, Item **items);
void sql_free_items(Item *items, int count);

#endif
